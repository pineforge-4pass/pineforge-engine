// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <pineforge/engine.hpp>
#include <pineforge/runtime_context.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/series.hpp>
#include <pineforge/ta.hpp>

using namespace pineforge;

static void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class MockSecurityStrategy : public pineforge::source::PineStrategyHost {
public:
    Series<double> _s_close;
    double _req_sec_0 = na<double>();
    double last_htf_val = na<double>();

    MockSecurityStrategy() {
        register_security_eval(0, "60", "15", false, false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) {
            return;
        }
        _req_sec_0 = bar.close;
        last_htf_val = _req_sec_0;
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
        if (is_first_tick_) {
            _s_close.push(current_bar_.close);
        } else {
            _s_close.update(current_bar_.close);
        }
        if (!is_na(_req_sec_0)) {
            last_htf_val = _req_sec_0;
        }
    }
};

class LowerTimeframeSecurityHarness : public pineforge::source::PineStrategyHost {
public:
    int evaluations = 0;
    std::vector<double> read;

    LowerTimeframeSecurityHarness() {
        register_security_eval(0, "7", "", false, false);
    }

    void evaluate_security(int, const Bar& bar, bool) override {
        ++evaluations;
        value = bar.close;
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
        read.push_back(value);
    }

private:
    double value = na<double>();
};

// Finer bars to hand in beside the chart's own, on the path of its prices.
static std::vector<Bar> finer_bars(const std::vector<Bar>& chart, int count, int seconds) {
    std::vector<Bar> out;
    for (const Bar& bar : chart) {
        for (const Bar& finer : runtime_subdivide(bar, {count, seconds})) out.push_back(finer);
    }
    return out;
}

class LowerTimeframeArrayHarness : public pineforge::source::PineStrategyHost {
public:
    double _req_sec_0 = na<double>();
    std::vector<int> completed_counts_per_input_bar;
    std::vector<double> completed_closes;

    LowerTimeframeArrayHarness() {
        register_security_lower_tf_eval(0, "5", "");
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) {
            return;
        }

        if (static_cast<int>(completed_counts_per_input_bar.size()) <= bar_index_) {
            completed_counts_per_input_bar.resize(static_cast<std::size_t>(bar_index_) + 1, 0);
        }
        completed_counts_per_input_bar[static_cast<std::size_t>(bar_index_)]++;
        completed_closes.push_back(bar.close);
        _req_sec_0 = bar.close;
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
    }
};

class HigherTimeframeUnknownInputHarness : public pineforge::source::PineStrategyHost {
public:
    HigherTimeframeUnknownInputHarness() {
        register_security_eval(0, "60", "", false, false);
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
    }
};

class HelperSecurityTaHarness : public pineforge::source::PineStrategyHost {
public:
    ta::EMA _ta_ema_1{3};
    ta::EMA _sec0__ta_ema_1{3};
    double _req_sec_0 = na<double>();
    std::vector<double> hourly_emas;
    double last_main_ema = na<double>();

    HelperSecurityTaHarness() {
        register_security_eval(0, "60", "15", false, false);
    }

    double f() {
        return _ta_ema_1.compute(current_bar_.close);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) {
            return;
        }
        _req_sec_0 = _sec0__ta_ema_1.compute(bar.close);
        hourly_emas.push_back(_req_sec_0);
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
        last_main_ema = f();
    }
};

void test_request_security_hook_dispatches_completed_values() {
    MockSecurityStrategy strat;

    std::vector<Bar> input_bars = {
        {10.0, 10.0, 10.0, 10.0, 100.0, 0},
        {20.0, 20.0, 20.0, 20.0, 100.0, 900000},
        {30.0, 30.0, 30.0, 30.0, 100.0, 1800000},
        {40.0, 40.0, 40.0, 40.0, 100.0, 2700000},
        {50.0, 50.0, 50.0, 50.0, 100.0, 3600000}
    };

    strat.run(input_bars.data(), input_bars.size(), "15", "15", false, 4, MagnifierDistribution::ENDPOINTS);

    require(!is_na(strat.last_htf_val),
            "request.security hook should receive at least one completed value");
    require(std::abs(strat.last_htf_val - 40.0) < 1e-9,
            "request.security hook should receive the last completed higher-timeframe close");

    std::cout << "test_request_security_hook_dispatches_completed_values passed.\n";
}

// expectation corrected: a refusal -> na on every chart bar, because the run has
// no bar of that timeframe. Recorded on TradingView: where it has no finer bars
// request.security reads na, and the script runs on.
void test_request_security_without_finer_bars_reads_na() {
    LowerTimeframeSecurityHarness strat;

    std::vector<Bar> input_bars = {
        {10.0, 10.0, 10.0, 10.0, 100.0, 0},
        {11.0, 11.0, 11.0, 11.0, 100.0, 900000},
        {12.0, 12.0, 12.0, 12.0, 100.0, 1800000},
    };

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "15",
        "15",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );
    require(strat.last_error().empty(),
            std::string("Unexpected lower-TF error: ") + strat.last_error());
    require(strat.evaluations == 0 && strat.read.size() == input_bars.size(),
            "A request without a loaded bar must not be evaluated, and every chart bar must run");
    for (const double value : strat.read)
        require(is_na(value), "A request without a loaded bar must read na");
    std::cout << "test_request_security_without_finer_bars_reads_na passed.\n";
}

void test_request_security_lower_tf_reads_the_finer_bars() {
    LowerTimeframeArrayHarness strat;

    std::vector<Bar> input_bars = {
        {100.0, 110.0, 90.0, 105.0, 90.0, 0},
        {105.0, 120.0, 100.0, 115.0, 120.0, 900000},
    };
    const auto finer = finer_bars(input_bars, 3, 300);
    require(strat.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5"),
            std::string("Finer bars refused: ") + strat.last_error());

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "15",
        "15",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );

    require(strat.last_error().empty(),
            std::string("Unexpected lower-TF error: ") + strat.last_error());
    require(strat.completed_counts_per_input_bar.size() == input_bars.size(),
            "The lower-TF request should count its evaluations per chart bar");
    require(strat.completed_counts_per_input_bar[0] == 3,
            "Three 5-minute bars should be evaluated on the first 15-minute bar");
    require(strat.completed_counts_per_input_bar[1] == 3,
            "Three 5-minute bars should be evaluated on the second 15-minute bar");
    require(strat.completed_closes.size() == 6,
            "Every finer bar should give one completed close");
    require(std::abs(strat.completed_closes.front() - finer.front().close) < 1e-9,
            "The first element should be the first finer bar's close");
    require(std::abs(strat.completed_closes.back() - 115.0) < 1e-9,
            "The last element should be the close of the last finer bar");
    require(std::abs(strat._req_sec_0 - 115.0) < 1e-9,
            "The request should hold the last finer bar's close");

    ReportC report{};
    strat.fill_report(&report);
    require(report.security_diag_len == 1,
            "The report should have a diagnostic row for the request");
    require(report.security_diag[0].feed_count == 6,
            "The request should be fed one bar per 5 minutes");
    require(report.security_diag[0].eval_complete_count == 6,
            "Every finer bar should be evaluated as complete");
    require(report.security_diag[0].eval_partial_count == 0,
            "A lower-TF request should have no partial evaluation");
    BacktestEngine::free_report(&report);

    std::cout << "test_request_security_lower_tf_reads_the_finer_bars passed.\n";
}

void test_request_security_higher_tf_requires_inferable_input_tf() {
    HigherTimeframeUnknownInputHarness strat;

    std::vector<Bar> input_bars = {
        {10.0, 10.0, 10.0, 10.0, 100.0, 0},
    };

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "",
        "",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );
    require(
        !strat.last_error().empty(),
        "Higher-TF request.security should fail with an inference diagnostic when input_tf is unknown"
    );
    require(
        strat.last_error().find("request.security cannot infer input timeframe")
            != std::string::npos,
        std::string("Unexpected unknown-input-TF error: ") + strat.last_error()
    );
    std::cout << "test_request_security_higher_tf_requires_inferable_input_tf passed.\n";
}

// --- request.security_lower_tf harnesses ---
//
// These exercise the runtime contract used by the codegen lowering of
// ``request.security_lower_tf``: the engine resets
// ``lower_tf_sub_bar_index`` at the start of each chart bar's
// elements and increments it after every per-sub-bar dispatch
// so the codegen can detect index 0 and clear its accumulator vector.
class LowerTfArraySecurityHarness : public pineforge::source::PineStrategyHost {
public:
    std::vector<double> _req_sec_lower_tf_0{};
    std::vector<std::vector<double>> per_bar_arrays;
    std::vector<int> per_dispatch_indices;

    LowerTfArraySecurityHarness(const char* requested_tf) {
        register_security_lower_tf_eval(0, requested_tf, "");
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) {
            return;
        }
        per_dispatch_indices.push_back(security_lower_tf_sub_bar_index(0));
        if (security_lower_tf_sub_bar_index(0) == 0) {
            _req_sec_lower_tf_0.clear();
        }
        _req_sec_lower_tf_0.push_back(bar.close);
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
        per_bar_arrays.push_back(_req_sec_lower_tf_0);
    }
};

class LowerTfArrayUnsupportedTfHarness : public pineforge::source::PineStrategyHost {
public:
    LowerTfArrayUnsupportedTfHarness(const char* requested_tf) {
        register_security_lower_tf_eval(0, requested_tf, "");
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
    }
};

void test_request_security_lower_tf_array_5m_chart_with_1m_bars() {
    LowerTfArraySecurityHarness strat("1");

    std::vector<Bar> input_bars = {
        {100.0, 110.0, 90.0, 105.0, 100.0, 0},
        {105.0, 120.0, 100.0, 115.0, 100.0, 300000},
        {115.0, 130.0, 110.0, 125.0, 100.0, 600000},
    };
    const auto finer = finer_bars(input_bars, 5, 60);
    require(strat.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "1"),
            std::string("Finer bars refused: ") + strat.last_error());

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "5",
        "5",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );

    require(strat.per_bar_arrays.size() == 3,
            "Expected one captured array per chart bar");
    for (std::size_t i = 0; i < strat.per_bar_arrays.size(); ++i) {
        require(strat.per_bar_arrays[i].size() == 5,
                "5m chart with 1m lower-TF must produce 5 elements per chart bar");
    }

    require(strat.per_dispatch_indices.size() == 15,
            "Three chart bars * five sub-bars must produce 15 dispatches");
    for (int b = 0; b < 3; ++b) {
        for (int s = 0; s < 5; ++s) {
            int observed = strat.per_dispatch_indices[static_cast<std::size_t>(b * 5 + s)];
            require(observed == s,
                    "lower_tf_sub_bar_index must walk 0..ratio-1 per chart bar");
        }
    }

    // The last finer bar closes like its chart bar. Verifying the last
    // element gives a cheap chronological-ordering sanity check
    // (earliest -> latest within the chart bar).
    require(std::abs(strat.per_bar_arrays[0].back() - 105.0) < 1e-9,
            "Last lower-TF close of chart bar 0 must equal parent close");
    require(std::abs(strat.per_bar_arrays[1].back() - 115.0) < 1e-9,
            "Last lower-TF close of chart bar 1 must equal parent close");
    require(std::abs(strat.per_bar_arrays[2].back() - 125.0) < 1e-9,
            "Last lower-TF close of chart bar 2 must equal parent close");

    std::cout << "test_request_security_lower_tf_array_5m_chart_with_1m_bars passed.\n";
}

void test_request_security_lower_tf_array_60m_chart_with_1m_bars() {
    LowerTfArraySecurityHarness strat("1");

    std::vector<Bar> input_bars;
    for (int i = 0; i < 2; ++i) {
        input_bars.push_back({
            100.0 + i,
            110.0 + i,
            90.0 + i,
            105.0 + i,
            100.0,
            static_cast<int64_t>(i) * 3600000
        });
    }
    const auto finer = finer_bars(input_bars, 60, 60);
    require(strat.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "1"),
            std::string("Finer bars refused: ") + strat.last_error());

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "60",
        "60",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );

    require(strat.per_bar_arrays.size() == 2,
            "Expected one captured array per 60m chart bar");
    for (std::size_t i = 0; i < strat.per_bar_arrays.size(); ++i) {
        require(strat.per_bar_arrays[i].size() == 60,
                "60m chart with 1m lower-TF must produce 60 elements per chart bar");
    }

    std::cout << "test_request_security_lower_tf_array_60m_chart_with_1m_bars passed.\n";
}

void test_request_security_lower_tf_array_rejects_higher_timeframe() {
    LowerTfArrayUnsupportedTfHarness strat("60");

    std::vector<Bar> input_bars = {
        {100.0, 110.0, 90.0, 105.0, 100.0, 0},
        {105.0, 120.0, 100.0, 115.0, 100.0, 300000},
    };

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "5",
        "5",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );
    require(
        !strat.last_error().empty(),
        "request.security_lower_tf with a coarser timeframe than the chart should raise"
    );
    require(
        strat.last_error().find(
            "The timeframe must not be longer than the chart's"
        ) != std::string::npos,
        std::string("Unexpected higher-TF lower-TF-array error: ") + strat.last_error()
    );
    std::cout << "test_request_security_lower_tf_array_rejects_higher_timeframe passed.\n";
}

// expectation corrected: a refusal -> an empty array on every chart bar, because
// the run has no finer bar. Seven minutes need not divide fifteen. Recorded on
// TradingView: where it has no finer bars the array is there and has size 0.
void test_request_security_lower_tf_array_without_finer_bars_is_empty() {
    LowerTfArraySecurityHarness strat("7");

    std::vector<Bar> input_bars = {
        {100.0, 110.0, 90.0, 105.0, 100.0, 0},
        {105.0, 120.0, 100.0, 115.0, 100.0, 900000},
    };

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "15",
        "15",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );
    require(strat.last_error().empty(),
            std::string("Unexpected lower-TF-array error: ") + strat.last_error());
    require(strat.per_bar_arrays.size() == input_bars.size() && strat.per_dispatch_indices.empty(),
            "Every chart bar must run, and none may be given an element");
    for (const auto& array : strat.per_bar_arrays)
        require(array.empty(), "An array request without a loaded bar must be empty");
    std::cout << "test_request_security_lower_tf_array_without_finer_bars_is_empty passed.\n";
}

void test_request_security_helper_ta_uses_security_local_state() {
    HelperSecurityTaHarness strat;
    // The fixed hourly request and the chart each count their own closes.
    std::vector<Bar> input_bars = {
        {10.0, 10.0, 10.0, 10.0, 100.0, 0},
        {20.0, 20.0, 20.0, 20.0, 100.0, 900000},
        {30.0, 30.0, 30.0, 30.0, 100.0, 1800000},
        {40.0, 40.0, 40.0, 40.0, 100.0, 2700000},
        {50.0, 50.0, 50.0, 50.0, 100.0, 3600000},
        {60.0, 60.0, 60.0, 60.0, 100.0, 4500000},
        {70.0, 70.0, 70.0, 70.0, 100.0, 5400000},
        {80.0, 80.0, 80.0, 80.0, 100.0, 6300000},
        {90.0, 90.0, 90.0, 90.0, 100.0, 7200000},
        {100.0, 100.0, 100.0, 100.0, 100.0, 8100000},
        {110.0, 110.0, 110.0, 110.0, 100.0, 9000000},
        {120.0, 120.0, 120.0, 120.0, 100.0, 9900000},
    };

    strat.run(
        input_bars.data(),
        static_cast<int>(input_bars.size()),
        "15",
        "15",
        false,
        4,
        MagnifierDistribution::ENDPOINTS
    );

    require(strat.hourly_emas.size() == 3, "expected three completed hourly evaluations");
    // expectation corrected: 40,60 -> na,na, because #1380: the requested ta.ema warm-up measured on TradingView with owned scripts (2026-12-07, 15-minute and 5-minute charts).
    require(is_na(strat.hourly_emas[0]) && is_na(strat.hourly_emas[1]),
            "two hourly closes cannot seed EMA(3)");
    // The same measurement: the first value is the mean of the first three requested closes.
    require(strat.hourly_emas[2] == (40.0 + 80.0 + 120.0) / 3,
            "the first finite helper EMA uses the three hourly closes");
    // The chart's own ta.ema, not a requested series: the request rules do not reach it.
    require(strat.last_main_ema == 110.0, "the chart helper uses all twelve quarter-hour closes");

    std::cout << "test_request_security_helper_ta_uses_security_local_state passed.\n";
}

// Plain request.security with a target TF strictly finer than script_tf
// (e.g. "5" on a 15m chart, fed from 1m input bars) completes its own
// aggregation R = script/requested times per calling bar, and each completed
// period enters the requested history. The script reads the FIRST intrabar of
// its calling bar under lookahead_on and the LAST one under lookahead_off, as
// it does on a second feed (test_ltf_lookahead_first_bucket.cpp). Two recorded
// scripts rest on that:
//   - ta.highest(high,20)[1], lookahead_off, "5" on 15m: 100.0%, and 93.7%
//     when the history advanced once per calling bar
//   - ta.rsi(close,7)[1], lookahead_on, "5" on 15m: 100.0%, and 50.5% when the
//     script read the calling bar's last period
class FinerTfHarness : public pineforge::source::PineStrategyHost {
public:
    std::vector<int64_t> published_ts;  // bucket-start ts of is_complete evals
    std::vector<int64_t> evaluated_ts;  // every requested-context evaluation
    std::vector<int64_t> chart_last_eval_ts;
    int requested_new_slot_count = 0;
    int64_t last_evaluated_ts = -1;

    explicit FinerTfHarness(bool lookahead_on, const char* requested_tf = "5",
                            const char* input_tf = "1") {
        register_security_eval(0, requested_tf, input_tf, lookahead_on, false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0) {
            return;
        }
        if (security_series_slot_is_new(sec_id)) {
            ++requested_new_slot_count;
        }
        evaluated_ts.push_back(bar.timestamp);
        last_evaluated_ts = bar.timestamp;
        if (is_complete) {
            published_ts.push_back(bar.timestamp);
        }
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
        chart_last_eval_ts.push_back(last_evaluated_ts);
    }

};

void test_request_security_finer_tf_reads_first_or_last_period() {
    // 30 one-minute bars = two 15m calling bars = six 5m security buckets
    // starting at 0, 300k, 600k, 900k, 1.2M, 1.5M ms. The calling bars start
    // at 0 and 900k.
    std::vector<Bar> input_bars;
    for (int i = 0; i < 30; ++i) {
        double px = 100.0 + i;
        input_bars.push_back(
            {px, px + 1.0, px - 1.0, px + 0.5, 10.0,
             static_cast<int64_t>(i) * 60000});
    }

    const std::vector<int64_t> every_period = {0, 300000, 600000, 900000, 1200000, 1500000};

    FinerTfHarness off(false);
    off.run(input_bars.data(), static_cast<int>(input_bars.size()),
            "1", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    require(off.last_error().empty(),
            "lookahead_off finer-TF security run should succeed: " + off.last_error());
    require(off.published_ts == every_period,
            "lookahead_off finer-TF security must publish EVERY completed security "
            "period: expected one publish per 5m bucket, got "
            + std::to_string(off.published_ts.size()));
    require(off.chart_last_eval_ts == std::vector<int64_t>{600000, 1500000},
            "lookahead_off must read the LAST intrabar of the calling bar");

    FinerTfHarness on(true);
    on.run(input_bars.data(), static_cast<int>(input_bars.size()),
           "1", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    require(on.last_error().empty(),
            "lookahead_on finer-TF security run should succeed: " + on.last_error());
    // expectation corrected: {600000, 1500000} -> every period, because the one
    // publication per calling bar held for a single feed only. The recorded
    // script with [1] reads the same period either way.
    require(on.published_ts == every_period,
            "lookahead_on finer-TF security must publish EVERY completed security "
            "period: expected one publish per 5m bucket, got "
            + std::to_string(on.published_ts.size()));
    require(on.chart_last_eval_ts == std::vector<int64_t>{0, 900000},
            "lookahead_on must read the FIRST intrabar of the calling bar");

    std::cout << "test_request_security_finer_tf_reads_first_or_last_period passed.\n";
}

void test_request_security_finer_tf_publishes_on_shortened_calling_bar() {
    // A UTC RTH session has 26 x 15m input bars. On a 60m chart the last
    // calling bar is session-clipped to 15:30-16:00 and completes on the
    // 15:45 input bar. Its script reads the 15:30 bar, and the 15:45 one still
    // enters the requested history.
    constexpr int64_t session_open = 9 * 3'600'000 + 30 * 60'000;
    std::vector<Bar> input_bars;
    input_bars.reserve(26);
    for (int i = 0; i < 26; ++i) {
        const double px = 100.0 + i;
        input_bars.push_back(
            {px, px + 1.0, px - 1.0, px + 0.5, 10.0,
             session_open + static_cast<int64_t>(i) * 900'000});
    }

    FinerTfHarness on(
        /*lookahead_on=*/true, /*requested_tf=*/"15", /*input_tf=*/"15");
    on.set_syminfo_timezone("UTC");
    on.set_syminfo_session("0930-1600:23456");
    on.run(input_bars.data(), static_cast<int>(input_bars.size()),
           "15", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    require(on.last_error().empty(),
            "shortened-session lookahead_on run should succeed: "
                + on.last_error());
    require(on.evaluated_ts.size() == input_bars.size(),
            "factor A must preserve one requested-context evaluation per "
            "15m input bar");

    // expectation corrected: the last 15m bar of each calling bar -> all 26, and
    // each script reads the calling bar's first one, because a single feed goes
    // the way of a second feed (test_ltf_lookahead_first_bucket.cpp).
    require(on.published_ts == on.evaluated_ts,
            "lookahead_on must publish every completed finer period");
    std::vector<int64_t> first_periods;
    for (int i = 0; i < 26; i += 4) first_periods.push_back(session_open + i * int64_t{900'000});
    require(on.chart_last_eval_ts == first_periods,
            "lookahead_on must read the first 15m bar of every real 60m calling "
            "bar, including the 15:30-16:00 clipped bar");

    FinerTfHarness off(
        /*lookahead_on=*/false, /*requested_tf=*/"15", /*input_tf=*/"15");
    off.set_syminfo_timezone("UTC");
    off.set_syminfo_session("0930-1600:23456");
    off.run(input_bars.data(), static_cast<int>(input_bars.size()),
            "15", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    require(off.last_error().empty(),
            "shortened-session lookahead_off run should succeed: "
                + off.last_error());
    require(off.evaluated_ts.size() == input_bars.size(),
            "lookahead_off requested-context evaluation cadence must remain "
            "one per 15m input bar");
    require(off.published_ts == off.evaluated_ts,
            "lookahead_off must keep publishing every completed finer period");

    std::cout << "test_request_security_finer_tf_publishes_on_shortened_calling_bar passed.\n";
}

void test_request_security_finer_tf_sparse_boundary_keeps_the_callers_apart() {
    // Day 0 deliberately omits hour 23. The first day-1 input therefore makes
    // the 1D chart aggregator complete day 0 through its boundary fallback
    // while retaining day1 00:00 as the first child of the next caller. Day 0
    // must read its own first hour, never the retained bar, and every hour
    // enters the requested history once.
    constexpr int64_t day0 = 1'704'067'200'000;  // 2024-01-01 00:00 UTC
    constexpr int64_t hour = 3'600'000;
    std::vector<Bar> input_bars;
    input_bars.reserve(24);
    for (int i = 0; i <= 22; ++i) {
        const double px = 100.0 + i;
        input_bars.push_back(
            {px, px, px, px, 1.0, day0 + static_cast<int64_t>(i) * hour});
    }
    input_bars.push_back(
        {200.0, 200.0, 200.0, 200.0, 1.0, day0 + 24 * hour});
    std::vector<int64_t> every_hour;
    for (const Bar& bar : input_bars) every_hour.push_back(bar.timestamp);

    auto check = [&](FinerTfHarness& harness, const std::string& path) {
        require(harness.last_error().empty(),
                path + " sparse-boundary run should succeed: "
                    + harness.last_error());
        require(harness.requested_new_slot_count
                    == static_cast<int>(input_bars.size()),
                path + " must advance requested-context TA slots exactly once "
                    "per real input");
        // expectation corrected: day0 22:00 alone, delivered twice -> every hour
        // once, and day 0 reads 00:00, because a single feed goes the way of a
        // second feed (test_ltf_lookahead_first_bucket.cpp).
        require(harness.published_ts == every_hour,
                path + " must publish every hour once and in order");
        // expectation corrected: two -> one callbacks, because day 1 has one
        // of its hours and an unfinished bar is not calculated, on every
        // timeframe (docs/pages/lifecycle.md). Day 0 still sees only its own
        // first child.
        require(harness.chart_last_eval_ts == std::vector<int64_t>{day0},
                path + " the chart dispatch must precede retained day1 "
                    "input visibility");
        require(harness.evaluated_ts == every_hour,
                path + " must evaluate every input once");
    };

    FinerTfHarness batch(
        /*lookahead_on=*/true, /*requested_tf=*/"60", /*input_tf=*/"60");
    batch.run(input_bars.data(), static_cast<int>(input_bars.size()),
              "60", "1D", false, 4, MagnifierDistribution::ENDPOINTS);
    check(batch, "batch");

    FinerTfHarness magnified(
        /*lookahead_on=*/true, /*requested_tf=*/"60", /*input_tf=*/"60");
    magnified.run(input_bars.data(), static_cast<int>(input_bars.size()),
                  "60", "1D", true, 4,
                  MagnifierDistribution::ENDPOINTS);
    // Derived from the rule; the old value had no TradingView reading.
    check(magnified, "magnified batch");

    FinerTfHarness stream(
        /*lookahead_on=*/true, /*requested_tf=*/"60", /*input_tf=*/"60");
    require(stream.stream_begin(input_bars.data(), 23, "60", "1D"),
            "stream sparse-boundary warmup should succeed: "
                + stream.last_error());
    require(!stream.stream_push_bar(input_bars.back()),
            "stream must refuse the missing confirmed 23:00 interval");
    require(stream.last_error().find("in-session gap") != std::string::npos,
            "stream must name the missing confirmed input: " + stream.last_error());

    std::cout << "test_request_security_finer_tf_sparse_boundary_keeps_the_callers_apart passed.\n";
}

// Cadence guard: on the 1m-magnifier path (input_tf="1",
// script_tf="15", bar_magnifier on) a COARSER fixed-minute
// request.security — "60" (= 4 x 15m script bars) and "240" (= 16 x
// 15m script bars) — must latch/publish its aggregated value ONLY on
// the coarser-TF wall-clock boundary and hold it CONSTANT within the
// period. The suspected bug was that the security aggregator,
// being fed once per 1m sub-bar inside run_magnified_bar, would
// complete at requested_tf/4 (a "60" security updating every 15m
// instead of every 60m). The correct cadence is pure Pine-timeframe
// arithmetic — 60m = 4x15m, 240m = 16x15m — so this needs no TV data.
//
// The harness registers two coarser HTF securities reading `close`,
// captures the latched value once per SCRIPT bar (on_bar fires once
// per script bar on the magnifier path, after the per-sub-bar security
// feed), and asserts the observed per-script-bar cadence against the
// arithmetic expectation.
class MagnifierCoarserSecurityCadenceHarness : public pineforge::source::PineStrategyHost {
public:
    double _req_sec_60 = na<double>();
    double _req_sec_240 = na<double>();
    std::vector<double> sec60_per_script_bar;
    std::vector<double> sec240_per_script_bar;
    std::vector<double> script_close_per_script_bar;

    MagnifierCoarserSecurityCadenceHarness() {
        // Coarser fixed-minute HTFs, fed from a 1m input feed. sec 0 =
        // "60" (4x the 15m script bar), sec 1 = "240" (16x).
        register_security_eval(0, "60", "1", false, false);
        register_security_eval(1, "240", "1", false, false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (!is_complete) {
            return;
        }
        if (sec_id == 0) {
            _req_sec_60 = bar.close;
        } else if (sec_id == 1) {
            _req_sec_240 = bar.close;
        }
    }

    void on_source_bar(const Bar& bar) override {
        // One capture per script bar (magnifier on_bar fires only on the
        // last tick of the last sub-bar, after that sub-bar's security
        // feed has already published any boundary completion).
        sec60_per_script_bar.push_back(_req_sec_60);
        sec240_per_script_bar.push_back(_req_sec_240);
        script_close_per_script_bar.push_back(bar.close);
    }
};

void test_request_security_magnifier_coarser_tf_cadence() {
    MagnifierCoarserSecurityCadenceHarness strat;

    // 480 gap-free 1m bars = 32 x 15m script bars = 8 x 60m periods =
    // 2 x 240m periods. Distinct, monotonic closes (100 + i) make every
    // bar individually identifiable, so a value that tracked the 15m
    // close every bar is trivially distinguishable from one latched to
    // the coarser boundary. Timestamps start at epoch 0 so 60m/240m
    // UTC-epoch buckets align cleanly.
    const int kInputBars = 480;
    const int kScriptTfMin = 15;      // 15m script bars
    const int kSubPerScript = kScriptTfMin;   // 15 x 1m per script bar
    std::vector<Bar> input_bars;
    input_bars.reserve(kInputBars);
    for (int i = 0; i < kInputBars; ++i) {
        double px = 100.0 + i;   // distinct monotonic close per 1m bar
        input_bars.push_back(
            {px, px + 0.5, px - 0.5, px, 10.0,
             static_cast<int64_t>(i) * 60000});
    }

    strat.run(input_bars.data(), static_cast<int>(input_bars.size()),
              "1", "15", /*bar_magnifier=*/true, 4,
              MagnifierDistribution::ENDPOINTS);
    require(strat.last_error().empty(),
            "magnifier coarser-TF security run should succeed: " + strat.last_error());

    const int expected_script_bars = kInputBars / kSubPerScript;  // 32
    require(static_cast<int>(strat.sec60_per_script_bar.size())
                == expected_script_bars,
            "expected one latched sec value capture per script bar, got "
                + std::to_string(strat.sec60_per_script_bar.size()));

    // --- Arithmetic expectation (pure Pine TF cadence, no TV data) ---
    // Script bar k covers 1m bars [15k, 15k+14]; its last 1m bar is
    // 15k+14. A "60" bucket completes at 1m bar index 59, 119, 179, ...
    // (every 60 bars); a "240" bucket at 239, 479, ... For close(i) =
    // 100 + i the completed HTF close is 100 + (last 1m bar of bucket).
    const int sub60 = 60;    // 60m spans 60 x 1m bars
    const int sub240 = 240;  // 240m spans 240 x 1m bars
    std::vector<double> expected_sec60(expected_script_bars, na<double>());
    std::vector<double> expected_sec240(expected_script_bars, na<double>());
    double latched60 = na<double>();
    double latched240 = na<double>();
    for (int k = 0; k < expected_script_bars; ++k) {
        int last_1m = k * kSubPerScript + (kSubPerScript - 1);  // 15k+14
        // Has a 60m / 240m bucket boundary completed at or before this
        // script bar's final 1m bar? Boundary completes at 1m index
        // (n*period - 1). i.e. (last_1m + 1) % period == 0 marks a fresh
        // completion landing exactly on this script bar.
        if ((last_1m + 1) % sub60 == 0) {
            latched60 = 100.0 + last_1m;
        }
        if ((last_1m + 1) % sub240 == 0) {
            latched240 = 100.0 + last_1m;
        }
        expected_sec60[k] = latched60;
        expected_sec240[k] = latched240;
    }

    // --- Emit the observed per-script-bar table (report evidence) ---
    std::cout << "  [cadence] per-script-bar latched security values:\n";
    std::cout << "  bar | script_close |   sec60(obs/exp)   |  sec240(obs/exp)\n";
    for (int k = 0; k < expected_script_bars; ++k) {
        auto fmt = [](double v) {
            return is_na(v) ? std::string("na") : std::to_string(v);
        };
        std::cout << "  " << (k < 10 ? " " : "") << k
                  << "  | " << strat.script_close_per_script_bar[k]
                  << "     | " << fmt(strat.sec60_per_script_bar[k])
                  << " / " << fmt(expected_sec60[k])
                  << "   | " << fmt(strat.sec240_per_script_bar[k])
                  << " / " << fmt(expected_sec240[k]) << "\n";
    }

    // --- Assert cadence: value latches only on the coarser boundary
    //     and holds constant within the period. ---
    for (int k = 0; k < expected_script_bars; ++k) {
        double obs60 = strat.sec60_per_script_bar[k];
        double exp60 = expected_sec60[k];
        require(is_na(obs60) == is_na(exp60),
                "sec60 na-ness mismatch at script bar " + std::to_string(k)
                    + " (obs na=" + std::to_string(is_na(obs60))
                    + ", exp na=" + std::to_string(is_na(exp60)) + ")");
        if (!is_na(exp60)) {
            require(std::abs(obs60 - exp60) < 1e-9,
                    "sec60 latched value wrong at script bar "
                        + std::to_string(k) + ": obs " + std::to_string(obs60)
                        + " vs exp " + std::to_string(exp60)
                        + " (a value tracking the 15m close would be "
                        + std::to_string(strat.script_close_per_script_bar[k])
                        + ")");
        }

        double obs240 = strat.sec240_per_script_bar[k];
        double exp240 = expected_sec240[k];
        require(is_na(obs240) == is_na(exp240),
                "sec240 na-ness mismatch at script bar " + std::to_string(k));
        if (!is_na(exp240)) {
            require(std::abs(obs240 - exp240) < 1e-9,
                    "sec240 latched value wrong at script bar "
                        + std::to_string(k) + ": obs " + std::to_string(obs240)
                        + " vs exp " + std::to_string(exp240));
        }
    }

    // --- Direct anti-bug checks: the value MUST NOT track the 15m close
    //     every bar, and MUST hold constant strictly within a period. ---
    // Script bar 4 sits one script bar past the first 60m completion
    // (bar 3). Under the cadence bug the "60" security would re-complete every 15m
    // and read the script-bar-4 15m close (174); the correct latch holds
    // the 60m close from bar 3 (159).
    require(!is_na(strat.sec60_per_script_bar[4]),
            "sec60 should be latched (non-na) by script bar 4");
    require(std::abs(strat.sec60_per_script_bar[4] - 159.0) < 1e-9,
            "sec60 at script bar 4 must hold the prior 60m close (159), not re-latch");
    require(std::abs(strat.sec60_per_script_bar[4]
                     - strat.script_close_per_script_bar[4]) > 1e-6,
            "sec60 must NOT track the 15m script close every bar (cadence symptom)");
    // Constant across the whole 60m period bars 4,5,6 (all latch 159).
    require(std::abs(strat.sec60_per_script_bar[5] - 159.0) < 1e-9
                && std::abs(strat.sec60_per_script_bar[6] - 159.0) < 1e-9,
            "sec60 must hold CONSTANT within the 60m period (bars 4-6 == 159)");
    // sec60 changes exactly at the boundary (bar 7 -> 219).
    require(std::abs(strat.sec60_per_script_bar[7] - 219.0) < 1e-9,
            "sec60 must advance to the next 60m close (219) at the bar-7 boundary");

    std::cout << "test_request_security_magnifier_coarser_tf_cadence passed.\n";
}

int main() {
    test_request_security_hook_dispatches_completed_values();
    test_request_security_magnifier_coarser_tf_cadence();
    test_request_security_finer_tf_reads_first_or_last_period();
    test_request_security_finer_tf_publishes_on_shortened_calling_bar();
    test_request_security_finer_tf_sparse_boundary_keeps_the_callers_apart();
    test_request_security_without_finer_bars_reads_na();
    test_request_security_lower_tf_reads_the_finer_bars();
    test_request_security_higher_tf_requires_inferable_input_tf();
    test_request_security_helper_ta_uses_security_local_state();
    test_request_security_lower_tf_array_5m_chart_with_1m_bars();
    test_request_security_lower_tf_array_60m_chart_with_1m_bars();
    test_request_security_lower_tf_array_rejects_higher_timeframe();
    test_request_security_lower_tf_array_without_finer_bars_is_empty();
    return 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
