#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>
#include <vector>

#include <pineforge/ta.hpp>

using namespace pineforge;

static bool near(double a, double b, double tol = 1e-9) {
    if (is_na(a) && is_na(b)) return true;
    if (is_na(a) || is_na(b)) return false;
    return std::fabs(a - b) < tol;
}

struct SarBar {
    double high;
    double low;
    double close;
};

static std::vector<double> pine_sar_reference(const std::vector<SarBar>& bars,
                                              double start,
                                              double inc,
                                              double maxv) {
    std::vector<double> out;
    out.reserve(bars.size());

    double result = na<double>();
    double max_min = na<double>();
    double acceleration = na<double>();
    bool is_below = false;

    for (std::size_t i = 0; i < bars.size(); ++i) {
        const SarBar& bar = bars[i];
        bool is_first_trend_bar = false;

        if (i == 0) {
            out.push_back(na<double>());
            continue;
        }

        if (i == 1) {
            if (bar.close > bars[i - 1].close) {
                is_below = true;
                max_min = bar.high;
                result = bars[i - 1].low;
            } else {
                is_below = false;
                max_min = bar.low;
                result = bars[i - 1].high;
            }
            acceleration = start;
            is_first_trend_bar = true;
        }

        result = result + acceleration * (max_min - result);

        if (is_below) {
            if (result > bar.low) {
                is_first_trend_bar = true;
                is_below = false;
                result = std::max(bar.high, max_min);
                max_min = bar.low;
                acceleration = start;
            }
        } else {
            if (result < bar.high) {
                is_first_trend_bar = true;
                is_below = true;
                result = std::min(bar.low, max_min);
                max_min = bar.high;
                acceleration = start;
            }
        }

        if (!is_first_trend_bar) {
            if (is_below) {
                if (bar.high > max_min) {
                    max_min = bar.high;
                    acceleration = std::min(acceleration + inc, maxv);
                }
            } else {
                if (bar.low < max_min) {
                    max_min = bar.low;
                    acceleration = std::min(acceleration + inc, maxv);
                }
            }
        }

        if (is_below) {
            result = std::min(result, bars[i - 1].low);
            if (i > 1) {
                result = std::min(result, bars[i - 2].low);
            }
        } else {
            result = std::max(result, bars[i - 1].high);
            if (i > 1) {
                result = std::max(result, bars[i - 2].high);
            }
        }

        out.push_back(result);
    }

    return out;
}

static int test_linreg_na_in_window() {
    int fails = 0;
    ta::Linreg lr(3);
    double nanv = std::numeric_limits<double>::quiet_NaN();
    lr.compute(1.0, 0.0);
    lr.compute(2.0, 0.0);
    double a = lr.compute(nanv, 0.0);
    if (!is_na(a)) {
        std::printf("FAIL linreg: expected na when window contains na\n");
        fails++;
    }
    lr.compute(4.0, 0.0);
    lr.compute(5.0, 0.0);
    double c = lr.compute(6.0, 0.0);
    if (is_na(c)) {
        std::printf("FAIL linreg: expected finite when window is all finite\n");
        fails++;
    }
    return fails;
}

static int test_percentrank_pine_semantics() {
    int fails = 0;
    {
        ta::PercentRank pr(3);
        double s[] = {1, 2, 3, 4};
        pr.compute(s[0]);
        pr.compute(s[1]);
        double o2 = pr.compute(s[2]);
        if (!is_na(o2)) {
            std::printf("FAIL percentrank: expected na at warmup\n");
            fails++;
        }
        double o3 = pr.compute(s[3]);
        if (!near(o3, 100.0)) {
            std::printf("FAIL percentrank basic: got %g want 100\n", o3);
            fails++;
        }
    }
    {
        // Two na in lookback: valid priors 20 and 30; current 40; both <= 40.
        // TV divides by LENGTH (4), not the valid count (2) -> 50% (finding 315).
        ta::PercentRank pr(4);
        double nanv = std::numeric_limits<double>::quiet_NaN();
        double seq[] = {10, 20, nanv, nanv, 30, 40};
        double last = na<double>();
        for (double v : seq) {
            last = pr.compute(v);
        }
        if (!near(last, 50.0)) {
            std::printf("FAIL percentrank na history: got %g want 50\n", last);
            fails++;
        }
    }
    {
        // Pin the partial (na-lead) warmup window rule: the denominator stays LENGTH
        // even when only one lookback value is non-na (finding 315). Lookback for the
        // final bar is {na, na, na, 10}: count = 1, valid = 1, but TV emits
        // 1/4 * 100 = 25 — never 1/1 * 100.
        ta::PercentRank pr(4);
        double nanv = std::numeric_limits<double>::quiet_NaN();
        double seq[] = {nanv, nanv, nanv, 10, 20};
        double last = na<double>();
        for (double v : seq) {
            last = pr.compute(v);
        }
        if (!near(last, 25.0)) {
            std::printf("FAIL percentrank partial-window denominator: got %g want 25\n", last);
            fails++;
        }
    }
    {
        ta::PercentRank pr(3);
        double seq[] = {10, 20, 30, 25};
        double last = na<double>();
        for (double v : seq) {
            last = pr.compute(v);
        }
        if (!near(last, 200.0 / 3.0)) {
            std::printf("FAIL percentrank denom: got %g want %g\n", last, 200.0 / 3.0);
            fails++;
        }
    }
    {
        // PercentRank uses Pine's fixed finite comparison band internally:
        // values at most 1e-10 above the current sample compare equal.
        ta::PercentRank causal(2);
        causal.compute(-10.0);
        causal.compute(-5.349999999999909);
        double got = causal.compute(-5.350000000000136);
        if (!near(got, 100.0)) {
            std::printf("FAIL percentrank fixed-band causal: got %g want 100\n", got);
            fails++;
        }

        ta::PercentRank inside(2);
        inside.compute(-1.0);
        inside.compute(9e-11);
        got = inside.compute(0.0);
        if (!near(got, 100.0)) {
            std::printf("FAIL percentrank fixed-band inside: got %g want 100\n", got);
            fails++;
        }

        ta::PercentRank endpoint(2);
        endpoint.compute(-1.0);
        endpoint.compute(1e-10);
        got = endpoint.compute(0.0);
        if (!near(got, 100.0)) {
            std::printf("FAIL percentrank fixed-band endpoint: got %g want 100\n", got);
            fails++;
        }

        ta::PercentRank outside(2);
        outside.compute(-1.0);
        outside.compute(1.1e-10);
        got = outside.compute(0.0);
        if (!near(got, 50.0)) {
            std::printf("FAIL percentrank fixed-band outside: got %g want 50\n", got);
            fails++;
        }
    }
    {
        const double inf = std::numeric_limits<double>::infinity();

        ta::PercentRank positive_inf(2);
        positive_inf.compute(-inf);
        positive_inf.compute(inf);
        double got = positive_inf.compute(inf);
        if (!near(got, 100.0)) {
            std::printf("FAIL percentrank positive infinity: got %g want 100\n", got);
            fails++;
        }

        ta::PercentRank negative_inf(2);
        negative_inf.compute(-inf);
        negative_inf.compute(inf);
        got = negative_inf.compute(-inf);
        if (!near(got, 50.0)) {
            std::printf("FAIL percentrank negative infinity: got %g want 50\n", got);
            fails++;
        }
    }
    {
        ta::PercentRank recomputed(2);
        recomputed.compute(-1.0);
        recomputed.compute(1.9e-10);
        recomputed.compute(0.0);
        double got = recomputed.recompute(1e-10);

        ta::PercentRank fresh(2);
        fresh.compute(-1.0);
        fresh.compute(1.9e-10);
        double want = fresh.compute(1e-10);
        if (!near(got, 100.0) || !near(got, want)) {
            std::printf("FAIL percentrank fixed-band recompute: got %g want %g\n", got, want);
            fails++;
        }
    }
    return fails;
}

// The last digit of a share, as recorded on TradingView.
static int test_percentrank_to_the_last_digit() {
    int fails = 0;
    struct Share { int count, length; double value; };
    const Share shares[] = {{7, 25, 28.0}, {14, 25, 56.0}};
    for (const auto& row : shares) {
        // The earlier values are the whole numbers below the length, once each,
        // and `count` of them are at most the newest one.
        ta::PercentRank rank(row.length);
        for (int i = 0; i < row.length; ++i) rank.compute(i);
        const double got = rank.compute(row.count - 1.0);
        if (got != row.value) {
            std::printf("FAIL percentrank, %d of %d: got %.17g want %.17g\n",
                        row.count, row.length, got, row.value);
            ++fails;
        }
    }
    return fails;
}

// The last digit of a value between two others, as recorded on TradingView.
static int test_percentiles_to_the_last_digit() {
    int fails = 0;
    const auto check = [&fails](const char* name, std::size_t length, double percentage,
                                double got, double want) {
        if (got == want) return;
        std::printf("FAIL %s of %zu values at %g: got %.17g want %.17g\n",
                    name, length, percentage, got, want);
        ++fails;
    };
    // Each whole number below the length, once.
    const auto whole = [](int length) {
        std::vector<double> window;
        for (int i = 0; i < length; ++i) window.push_back(i);
        return window;
    };
    struct Percentile { std::vector<double> window; double percentage, value; };
    const Percentile linear[] = {
        {whole(25), 58.0, 14.0}, {whole(50), 29.0, 14.0},
        {whole(50), 57.0, 28.0}, {whole(100), 14.5, 14.0},
    };
    for (const auto& row : linear) {
        ta::PercentileLinearInterpolation percentile(static_cast<int>(row.window.size()));
        double got = na<double>();
        for (const double value : row.window) got = percentile.compute(value, row.percentage);
        check("percentile_linear_interpolation", row.window.size(), row.percentage, got, row.value);
    }
    const Percentile nearest[] = {
        {whole(25), 28.0, 7.0}, {whole(100), 55.0, 55.0}, {whole(200), 27.5, 55.0},
    };
    for (const auto& row : nearest) {
        ta::PercentileNearestRank percentile(static_cast<int>(row.window.size()));
        double got = na<double>();
        for (const double value : row.window) got = percentile.compute(value, row.percentage);
        check("percentile_nearest_rank", row.window.size(), row.percentage, got, row.value);
    }
    return fails;
}

static int test_ema_seeds_from_first_value() {
    int fails = 0;
    ta::EMA ema(5);
    const double alpha = 2.0 / 6.0;
    const double src[] = {10.0, 11.0, 13.0, 12.0, 14.0};

    double expected = na<double>();
    for (int i = 0; i < 5; ++i) {
        double got = ema.compute(src[i]);
        if (i == 0) {
            expected = src[i];
        } else {
            expected = alpha * src[i] + (1.0 - alpha) * expected;
        }
        if (!near(got, expected, 1e-12)) {
            std::printf("FAIL ema seed: i=%d got=%g want=%g\n", i, got, expected);
            fails++;
        }
    }
    return fails;
}

static int test_ema_ignores_na_inputs() {
    int fails = 0;
    ta::EMA ema(3);  // alpha = 0.5

    double a = ema.compute(10.0);
    if (!near(a, 10.0, 1e-12)) {
        std::printf("FAIL ema na ignore: first value got=%g want=10\n", a);
        fails++;
    }

    // ta.ema RETURNS NA on the na-input bar. The na neither updates nor
    // resets the recursion — the prior value survives as STATE (not as this
    // bar's output), which `c` below confirms by resuming the recursion from 10.
    double b = ema.compute(na<double>());
    // Recorded on TradingView (TA reading).
    if (!is_na(b)) {
        std::printf("FAIL ema na rule: na input should return na, got=%g want=na\n", b);
        fails++;
    }

    double c = ema.compute(14.0);
    // Recorded on TradingView (TA reading).
    if (!near(c, 12.0, 1e-12)) {
        std::printf("FAIL ema na ignore: post-na update got=%g want=12\n", c);
        fails++;
    }

    ta::EMA ema2(3);
    double l0 = ema2.compute(na<double>());
    if (!is_na(l0)) {
        std::printf("FAIL ema na ignore: leading na should return na\n");
        fails++;
    }
    double l1 = ema2.compute(5.0);
    if (!near(l1, 5.0, 1e-12)) {
        std::printf("FAIL ema na ignore: first non-na after leading na got=%g want=5\n", l1);
        fails++;
    }

    return fails;
}

static int test_sar_matches_pine_reference_initialization() {
    int fails = 0;
    ta::SAR sar(0.02, 0.02, 0.2);

    const std::vector<SarBar> bars = {
        {11.0,  9.0, 10.0},
        {12.0, 10.0, 12.0},
        {13.0, 11.0, 11.0},
        {11.5,  9.5, 10.0},
        {10.5,  8.5,  9.0},
        { 9.5,  8.8,  9.3},
    };
    const std::vector<double> expected = pine_sar_reference(bars, 0.02, 0.02, 0.2);

    for (std::size_t i = 0; i < bars.size(); ++i) {
        double got = sar.compute(bars[i].high, bars[i].low, bars[i].close);
        if (!near(got, expected[i], 1e-12)) {
            std::printf(
                "FAIL sar reference: i=%zu got=%g want=%g\n",
                i,
                got,
                expected[i]
            );
            fails++;
        }
    }

    return fails;
}

// TR class: handle_na default (false) returns na on the first bar, matching
// TradingView v6's documented ta.tr(handle_na) behaviour. handle_na = true
// preserves the legacy v4-style (high - low) first-bar fallback.
static int test_tr_handle_na_default_returns_na_on_first_bar() {
    int fails = 0;
    {
        ta::TR tr;  // default-constructed: handle_na = false
        double v = tr.compute(100.0, 90.0, 95.0);
        if (!is_na(v)) {
            std::printf("FAIL tr default: first bar got %g, want na\n", v);
            fails++;
        }
    }
    {
        ta::TR tr(false);  // explicit handle_na = false
        double v = tr.compute(100.0, 90.0, 95.0);
        if (!is_na(v)) {
            std::printf("FAIL tr explicit false: first bar got %g, want na\n", v);
            fails++;
        }
    }
    {
        ta::TR tr(true);  // legacy handle_na = true
        double v = tr.compute(100.0, 90.0, 95.0);
        if (!near(v, 10.0)) {
            std::printf("FAIL tr handle_na=true: first bar got %g, want 10.0\n", v);
            fails++;
        }
    }
    return fails;
}

// Both forms must compute identical TR values once a previous close exists
// (handle_na only affects the very first bar).
static int test_tr_subsequent_bars_match_regardless_of_handle_na() {
    int fails = 0;
    ta::TR tr_default;
    ta::TR tr_legacy(true);

    const double bars[][3] = {
        // {high, low, close}
        {100.0,  90.0,  95.0},
        {103.0,  97.0, 102.0},
        {101.0,  98.0,  99.0},
        {105.0, 100.0, 104.0},
    };
    const int n = sizeof(bars) / sizeof(bars[0]);

    for (int i = 0; i < n; ++i) {
        double a = tr_default.compute(bars[i][0], bars[i][1], bars[i][2]);
        double b = tr_legacy.compute(bars[i][0], bars[i][1], bars[i][2]);
        if (i == 0) {
            // Documented divergence on bar 0; values asserted in the dedicated
            // first-bar test above.
            continue;
        }
        if (!near(a, b)) {
            std::printf(
                "FAIL tr parity bar=%d: default=%g legacy=%g\n", i, a, b
            );
            fails++;
        }
    }
    return fails;
}

static std::size_t rci_constructor_bytes(int length) {
    global_allocation::live_bytes = 0;
    global_allocation::peak_bytes = 0;
    global_allocation::recording = true;
    std::size_t retained = 0;
    {
        ta::RCI indicator(length);
        retained = global_allocation::live_bytes;
    }
    global_allocation::recording = false;
    return retained;
}

static int test_rci_constructor_workspace() {
    int fails = 0;
    for (int length : {7, 37, 129}) {
        const auto small = rci_constructor_bytes(length);
        const auto large = rci_constructor_bytes(2 * length);
        const auto expected = static_cast<std::size_t>(length)
            * (sizeof(int) + sizeof(double));
        const bool valid = small > 0 && large > small && large - small == expected;
        std::printf("RCI workspace length=%d small=%zu large=%zu delta=%zu expected=%zu\n",
                    length, small, large, large >= small ? large - small : 0, expected);
        if (!valid) {
            std::printf("FAIL RCI constructor workspace length=%d\n", length);
            ++fails;
        }
    }
    return fails;
}

static double rci_pairwise_reference(const std::deque<double>& window) {
    const int n = static_cast<int>(window.size());
    const double mean = (n - 1) / 2.0;
    double cross = 0.0, time_ss = 0.0, price_ss = 0.0;
    for (int i = 0; i < n; ++i) {
        int less = 0, equal = 0;
        for (double value : window) {
            less += value < window[i];
            equal += value == window[i];
        }
        const double rank = less + (equal - 1) / 2.0;
        cross += (i - mean) * (rank - mean);
        time_ss += (i - mean) * (i - mean);
        price_ss += (rank - mean) * (rank - mean);
    }
    // expectation corrected: rank distance -> Spearman's correlation, because ties take average ranks.
    // expectation corrected: 50 -> na, because a flat window has zero price-rank variance.
    // Agreement with TradingView's RCI values is unverified.
    return price_ss == 0.0 ? na<double>() : 100.0 * cross / std::sqrt(time_ss * price_ss);
}

static int test_rci_live_window_values() {
    int fails = 0;
    const double values[] = {3.0, 1.0, 1.0, 2.0, 7.0, -0.0, 0.0,
                             5.0, -2.0, 5.0, 9.0, 4.0, 4.0, 2.0, 8.0};
    for (int length : {2, 5, 9}) {
        ta::RCI indicator(length);
        // expectation corrected: the last `length` numbers -> the newest `length` of length + 1
        // places, one for each bar in turn, because the bar of a missing value writes nothing and
        // shows what stood in its place, 0 at first (measured on TradingView with owned scripts,
        // 2026-12-22).
        std::vector<double> places(length + 1, 0.0);
        int bar = 0;
        for (double value : values) {
            double& place = places[bar % (length + 1)];
            const auto expected = [&] {
                std::deque<double> window;
                for (int i = bar - length + 1; i <= bar && i >= 0; ++i)
                    window.push_back(places[i % (length + 1)]);
                return window.empty() ? na<double>() : rci_pairwise_reference(window);
            };
            place = value;
            if (!near(indicator.compute(value), expected())) ++fails;
            for (int tick = 0; tick < 4; ++tick) {
                place = value + (tick - 1) * 0.25;
                if (!near(indicator.recompute(place), expected())) ++fails;
            }
            if (!is_na(indicator.compute(na<double>()))) ++fails;
            bar += 2;
        }
    }
    if (fails) std::printf("FAIL RCI live-window pairwise comparisons: %d\n", fails);
    return fails;
}

// RSI = 100 * gains / (gains + losses), of two averages. The first ones are those of the first 14 changes. Each later
// one takes 13 parts of the last average and one part of the new change.
static int test_rsi_goes_on_from_the_average_of_its_first_changes() {
    int fails = 0;
    ta::RSI rsi(14);
    // Up 2 and down 1 in turn, seven times each: the averages are 1 and 1/2.
    for (const double close : {40.0, 42.0, 41.0, 43.0, 42.0, 44.0, 43.0, 45.0, 44.0, 46.0, 45.0, 47.0, 46.0, 48.0})
        if (!is_na(rsi.compute(close))) ++fails;
    if (!near(rsi.compute(47.0), 100 * 1 / 1.5)) ++fails;
    // Up 2: the averages are 15/14 and 13/28.
    if (!near(rsi.compute(49.0), 100 * 30.0 / 43)) ++fails;
    // Down 4: the averages are 195/196 and 281/392.
    if (!near(rsi.compute(45.0), 100 * 390.0 / 671)) ++fails;
    if (fails) std::printf("FAIL RSI behind its first changes: %d\n", fails);
    return fails;
}

int main() {
    int fails = test_linreg_na_in_window()
              + test_percentrank_pine_semantics()
              + test_percentrank_to_the_last_digit()
              + test_percentiles_to_the_last_digit()
              + test_ema_seeds_from_first_value()
              + test_ema_ignores_na_inputs()
              + test_sar_matches_pine_reference_initialization()
              + test_tr_handle_na_default_returns_na_on_first_bar()
              + test_tr_subsequent_bars_match_regardless_of_handle_na()
              + test_rci_constructor_workspace()
              + test_rci_live_window_values()
              + test_rsi_goes_on_from_the_average_of_its_first_changes();
    if (fails > 0) {
        std::printf("test_ta: %d TA checks failed\n", fails);
        return 1;
    }
    return 0;
}
