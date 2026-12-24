// The chart is the upper bound for an intrabar request.
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

// Minimal harness exposing register_security_lower_tf_eval (protected
// in BacktestEngine) so each case wires exactly one LTF security with
// the timeframe combo under test.
struct LtfBoundHarness : public pineforge::source::PineStrategyHost {
    std::vector<int> counts;
    int children = 0;
    void on_source_bar(const Bar&) override {
        counts.push_back(children);
        children = 0;
    }
    void evaluate_security(int, const Bar&, bool publish) override {
        if (publish) ++children;
    }

    explicit LtfBoundHarness(const std::string& requested_tf) {
        // Pass empty input_tf at register time; validate_security_timeframes
        // (driven from run()) is the layer under test and re-runs the full
        // matrix once script_tf_ + input_tf_ are known.
        register_security_lower_tf_eval(0, requested_tf, "");
    }
};

// Run a tiny synthetic feed so validate_security_timeframes is invoked
// through the normal engine path and any thrown error is captured as
// last_error(). Returns last_error() (empty on success).
std::string run_with(LtfBoundHarness& strat,
                     const std::string& input_tf,
                     const std::string& script_tf) {
    // Two bars 15 minutes apart so detect_timeframe doesn't kick in
    // (input_tf is supplied explicitly anyway). The exact OHLCV is
    // irrelevant -- validation runs before any feed.
    std::vector<Bar> bars = {
        {10.0, 10.0, 10.0, 10.0, 100.0, 0},
        {11.0, 11.0, 11.0, 11.0, 100.0, 900000},
    };
    strat.run(bars.data(), static_cast<int>(bars.size()),
              input_tf, script_tf, false, 4,
              MagnifierDistribution::ENDPOINTS);
    return strat.last_error();
}

void expect_contains(const std::string& haystack, const std::string& needle,
                     const char* label) {
    if (haystack.find(needle) == std::string::npos) {
        std::cerr << label << ": expected error to contain '" << needle
                  << "' but got: '" << haystack << "'\n";
        assert(false);
    }
}

// 1. req=30 > script=15 -> reject (must be finer than script TF)
void test_req_above_script_rejected() {
    LtfBoundHarness strat("30");
    auto err = run_with(strat, "1", "15");
    assert(!err.empty());
    expect_contains(err, "must be finer than script timeframe '15'",
                    "test_req_above_script_rejected");
    std::cout << "test_req_above_script_rejected passed.\n";
}

// Recorded on TradingView, where a request can ask for na instead of an error: the unit
// decides before the count, however long the two last. The chart's own timeframe fits.
void test_unit_decides_before_count() {
    struct Chart : LtfBoundHarness {
        Chart() : LtfBoundHarness("1") {}
        bool takes(const char* chart, const char* requested) {
            script_tf_ = chart;
            return lower_timeframe_fits(requested);
        }
    } host;
    const struct { const char* chart; const char* requested; bool fits; } rows[] = {
        {"60", "240", false}, {"60", "1D", false}, {"60", "60", true},
        {"1440", "1D", false}, {"1440", "1440", true},
        {"1D", "2D", false}, {"1D", "1440", true}, {"1D", "720", true},
        {"10D", "1W", false}, {"10D", "1M", false}, {"10D", "10D", true},
        {"40D", "1W", false}, {"40D", "1M", false},
        {"1W", "2W", false}, {"1W", "14D", true}, {"1W", "1D", true},
        {"6W", "1M", false}, {"6W", "40D", true},
        {"1M", "40D", true}, {"1M", "1M", true},
    };
    for (const auto& row : rows) {
        if (host.takes(row.chart, row.requested) == row.fits) continue;
        std::cerr << row.requested << " on a chart of " << row.chart << " must be "
                  << (row.fits ? "an array\n" : "na\n");
        assert(false);
    }
    // A run stops for a larger unit. It also stops for a smaller one that lasts longer than
    // the chart bar, because the rows of that bar don't give it.
    LtfBoundHarness week("1W"), fortnight("14D");
    expect_contains(run_with(week, "15", "10D"), "must be finer than script timeframe '10D'",
                    "test_unit_decides_before_count");
    expect_contains(run_with(fortnight, "15", "1W"), "must be finer than script timeframe '1W'",
                    "test_unit_decides_before_count");
}

// Recorded on TradingView: a five-minute chart gives one five-minute
// child and refuses a ten-minute request.
// The chart timeframe is an inclusive limit, so a matching request yields one child per bar.
void test_chart_duration_is_inclusive() {
    LtfBoundHarness equal("5");
    const auto err = run_with(equal, "5", "5");
    assert(err.empty());
    assert((equal.counts == std::vector<int>{1, 1}));
    LtfBoundHarness above("10");
    const auto coarser = run_with(above, "5", "5");
    expect_contains(coarser, "must be finer than script timeframe '5'",
                    "test_chart_duration_is_inclusive");
}

// 3. Seven-minute ends are 7, 14 | 21, 28. The bar ending at 14 is there
// without its minute 12, too. The one starting at 14 finishes at 21.
// expectation corrected: {1, 2} -> {2, 2}, because a requested bar counts however
// many input bars it has (docs/pages/mtf.md, "Length of the array"). TradingView's
// own arrays hold one of a single minute (test_adapter_magnifier_intrabar_tapes.cpp).
void test_req_non_divisor_with_missing_input() {
    LtfBoundHarness strat("7");
    std::vector<Bar> bars;
    for (int i = 0; i < 30; ++i) {
        if (i == 12) continue;
        const double price = i + 1;
        bars.push_back({price, price, price, price, 1, i * 60000LL});
    }
    strat.run(bars.data(), static_cast<int>(bars.size()), "1", "15");
    if (!strat.last_error().empty() || strat.counts.size() != 2)
        std::cerr << "NOT COMPARED: error '" << strat.last_error()
                  << "'/empty, chart bars " << strat.counts.size() << "/2\n";
    assert(strat.last_error().empty());
    assert((strat.counts == std::vector<int>{2, 2}));
}

// 4. req=5 < script=15, 15%5==0, 5%1==0 -> accept
void test_req_divisor_of_script_accept() {
    LtfBoundHarness strat("5");
    auto err = run_with(strat, "1", "15");
    assert(err.empty() && "5m LTF on script=15 input=1 must validate");
    std::cout << "test_req_divisor_of_script_accept passed.\n";
}

// 5. req=1 == input=1 < script=15 -> accept (raw input passthrough)
void test_req_equals_input_passthrough_accept() {
    LtfBoundHarness strat("1");
    auto err = run_with(strat, "1", "15");
    assert(err.empty() && "1m LTF on script=15 input=1 must validate (raw passthrough)");
    std::cout << "test_req_equals_input_passthrough_accept passed.\n";
}

}  // namespace

int main() {
    test_req_above_script_rejected();
    test_unit_decides_before_count();
    test_chart_duration_is_inclusive();
    test_req_non_divisor_with_missing_input();
    test_req_divisor_of_script_accept();
    test_req_equals_input_passthrough_accept();
    std::cout << "All test_security_lower_tf_script_bound tests passed.\n";
    return 0;
}
