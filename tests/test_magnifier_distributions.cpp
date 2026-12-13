// Chart bars supply their own turning points. The public sampling arguments
// must not change the walk or the price of a stop crossed on a leg.

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"
#include <pineforge/bar.hpp>
#include <pineforge/magnifier.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

static bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) < tol;
}

class MagnifierProbeStrat : public pineforge::source::PineStrategyHost {
public:
    MagnifierProbeStrat() {
        initial_capital_ = 100000;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar& bar) override {
        (void)bar;
        if (bar_index_ == 0) {
            strategy_entry("L", true);
            // The second bar crosses the stop on its way to the low.
            strategy_exit("X", "L", std::numeric_limits<double>::quiet_NaN(),
                          /*stop_price=*/95.0);
        }
    }
};

// 30 15m bars with bar #1 dipping to 94.5 to hit the stop. All other bars
// stay in [99,102] so the stop is only triggered inside bar #1.
static std::vector<Bar> make_30_bars_with_dip() {
    std::vector<Bar> bars;
    bars.reserve(30);
    for (int i = 0; i < 30; ++i) {
        double o = 100.0, h = 102.0, l = 99.0, c = 101.0;
        if (i == 1) {
            o = 100.0; h = 100.5; l = 94.5; c = 96.0;
        }
        bars.push_back({o, h, l, c, 50.0, (int64_t)i * 15 * 60'000});
    }
    return bars;
}

struct RunResult {
    int n_trades;
    double exit_price;
    int64_t magnifier_sub_bars;
    int64_t magnifier_ticks;
    int magnifier_enabled;
};

static RunResult run_with_dist(MagnifierDistribution dist,
                               int samples,
                               bool volume_weighted = false) {
    MagnifierProbeStrat strat;
    if (volume_weighted) strat.set_magnifier_volume_weighted(true);
    auto bars = make_30_bars_with_dip();
    strat.run(bars.data(), (int)bars.size(), "15", "15",
              /*bar_magnifier=*/true, samples, dist);

    RunResult r{};
    r.n_trades = strat.trade_count();
    r.exit_price = (r.n_trades >= 1) ? strat.get_trade(0).exit_price
                                     : std::numeric_limits<double>::quiet_NaN();

    ReportC report{};
    strat.fill_report(&report);
    if (strat.last_run_status() != 0 || !strat.last_error().empty()
        || report.script_bars_processed != static_cast<int64_t>(bars.size())) {
        ++tests_failed;
        std::fprintf(stderr, "NOT COMPARED: expected status 0 and %zu chart bars, got %d and %lld (%s)\n",
                     bars.size(), strat.last_run_status(), (long long)report.script_bars_processed,
                     strat.last_error().c_str());
    }
    r.magnifier_sub_bars = report.magnifier_sub_bars_total;
    r.magnifier_ticks    = report.magnifier_sample_ticks_total;
    r.magnifier_enabled  = report.bar_magnifier_enabled;
    BacktestEngine::free_report(&report);
    return r;
}

static const char* dist_name(MagnifierDistribution d) {
    switch (d) {
        case MagnifierDistribution::UNIFORM:      return "UNIFORM";
        case MagnifierDistribution::COSINE:       return "COSINE";
        case MagnifierDistribution::TRIANGLE:     return "TRIANGLE";
        case MagnifierDistribution::ENDPOINTS:    return "ENDPOINTS";
        case MagnifierDistribution::FRONT_LOADED: return "FRONT_LOADED";
        case MagnifierDistribution::BACK_LOADED:  return "BACK_LOADED";
    }
    return "?";
}

static void test_each_distribution_engages_magnifier() {
    std::printf("test_each_distribution_engages_magnifier\n");
    const MagnifierDistribution dists[] = {
        MagnifierDistribution::UNIFORM,
        MagnifierDistribution::COSINE,
        MagnifierDistribution::TRIANGLE,
        MagnifierDistribution::FRONT_LOADED,
        MagnifierDistribution::BACK_LOADED,
        MagnifierDistribution::ENDPOINTS,
    };
    const int samples = 4;
    for (auto d : dists) {
        auto r = run_with_dist(d, samples);
        std::printf("  %-12s n_trades=%d exit=%.4f sub_bars=%lld ticks=%lld enabled=%d\n",
                    dist_name(d), r.n_trades, r.exit_price,
                    (long long)r.magnifier_sub_bars,
                    (long long)r.magnifier_ticks,
                    r.magnifier_enabled);
        CHECK(r.magnifier_enabled == 1);
        // expectation corrected: 30 sub-bars and 120 ticks -> 0 and 0, because chart corners are not synthesized samples.
        // Derived from src/native_execution_consumer.cpp:10508; the old value had no TradingView reading.
        CHECK(r.magnifier_sub_bars == 0);
        CHECK(r.magnifier_ticks == 0);
        // expectation corrected: differing trades -> one exit at 95, because every walk crosses the stop on the falling leg.
        // Derived from src/order_run.cpp:46; the old value had no TradingView reading.
        CHECK(r.n_trades == 1 && r.exit_price == 95.0);
    }
}

// Volume-weighted toggle is a separate setter, not a distribution enum value.
// Verify it engages the magnifier and produces a valid trade.
static void test_volume_weighted_engages_magnifier() {
    std::printf("test_volume_weighted_engages_magnifier\n");
    auto r = run_with_dist(MagnifierDistribution::ENDPOINTS, 4,
                           /*volume_weighted=*/true);
    std::printf("  VOLUME_WEIGHTED n_trades=%d exit=%.4f sub_bars=%lld ticks=%lld enabled=%d\n",
                r.n_trades, r.exit_price,
                (long long)r.magnifier_sub_bars,
                (long long)r.magnifier_ticks,
                r.magnifier_enabled);
    CHECK(r.magnifier_enabled == 1);
    // expectation corrected: positive sub-bars -> 0, because volume cannot create smaller bars.
    // Derived from src/native_execution_consumer.cpp:10508; the old value had no TradingView reading.
    CHECK(r.magnifier_sub_bars == 0 && r.magnifier_ticks == 0);
    CHECK(r.n_trades == 1);
    CHECK(r.exit_price == 95.0);
}

// The same input must give the same result on a second run.
static void test_distributions_are_deterministic() {
    std::printf("test_distributions_are_deterministic\n");
    const MagnifierDistribution dists[] = {
        MagnifierDistribution::UNIFORM,
        MagnifierDistribution::COSINE,
        MagnifierDistribution::TRIANGLE,
        MagnifierDistribution::FRONT_LOADED,
        MagnifierDistribution::BACK_LOADED,
        MagnifierDistribution::ENDPOINTS,
    };
    for (auto d : dists) {
        auto a = run_with_dist(d, 4);
        auto b = run_with_dist(d, 4);
        CHECK(a.n_trades == b.n_trades);
        CHECK(a.magnifier_sub_bars == b.magnifier_sub_bars);
        CHECK(a.magnifier_ticks == b.magnifier_ticks);
        if (a.n_trades == 1 && b.n_trades == 1) {
            CHECK(near(a.exit_price, b.exit_price));
        }
    }
    // Volume-weighted determinism in a separate run.
    auto vw1 = run_with_dist(MagnifierDistribution::ENDPOINTS, 4, true);
    auto vw2 = run_with_dist(MagnifierDistribution::ENDPOINTS, 4, true);
    CHECK(vw1.n_trades == vw2.n_trades);
    CHECK(vw1.magnifier_ticks == vw2.magnifier_ticks);
    if (vw1.n_trades == 1 && vw2.n_trades == 1) {
        CHECK(near(vw1.exit_price, vw2.exit_price));
    }
}

// Retired: it tested a removed special case.

static void test_chart_bar_destinations() {
    struct Reader final : source::PineStrategyHost {
        void on_source_bar(const Bar&) override {}
    };
    const Bar bars[] = {{100, 105, 95, 102, 1, 0}, {102, 104, 96, 103, 1000, 60000}};
    using Phase = NativePathPhase;
    const Phase phases[] = {Phase::Open, Phase::Low, Phase::High, Phase::Close,
                            Phase::Open, Phase::High, Phase::Low, Phase::Close};
    const double prices[] = {100, 95, 105, 102, 102, 104, 96, 103};
    for (int n : {1, 2}) {
        Reader host;
        host.fixture_retain_all_events();
        host.set_magnifier_volume_weighted(true);
        const char* tf = n == 1 ? "" : "1";
        host.run(bars, n, tf, tf, true, 8, MagnifierDistribution::UNIFORM);
        if (host.last_run_status() != 0 || !host.last_error().empty()) {
            ++tests_failed;
            std::fprintf(stderr, "NOT COMPARED: expected status 0, got %d (%s)\n",
                         host.last_run_status(), host.last_error().c_str());
            continue;
        }
        std::vector<NativeDriverPoint> points;
        for (const auto& event : host.native_events(0))
            if (event.driver) points.push_back(*event.driver);
        const auto expected = static_cast<std::size_t>(4 * n);
        if (points.size() != expected) {
            ++tests_failed;
            std::fprintf(stderr, "NOT COMPARED: expected %zu chart points, got %zu\n",
                         expected, points.size());
            continue;
        }
        for (std::size_t i = 0; i < points.size(); ++i) {
            CHECK(points[i].coordinate.path_phase == phases[i]);
            CHECK(points[i].raw_price == prices[i]);
            CHECK(points[i].coordinate.distribution_point == 0);
        }
    }
}

int main() {
    test_each_distribution_engages_magnifier();
    test_volume_weighted_engages_magnifier();
    test_distributions_are_deterministic();
    test_chart_bar_destinations();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
