/*
 * test_ta_ma_warmup_extra.cpp — warmup, na-propagation and sliding-window
 * eviction coverage for the moving-average primitives in
 * src/ta_moving_averages.cpp that were left un-exercised by test_ta.cpp /
 * test_ta_indicators_extras.cpp / test_ta_rma_warmup.cpp.
 *
 * RMA, WMA and HMA skip missing inputs. Fixed SMA handles the seed boundary
 * and rolls across the 256th observation. VWMA evicts old source/volume
 * pairs, and HMA returns na while an inner WMA is still warming up.
 *
 * NDEBUG-PROOF: this test never uses bare assert(). It uses a returning
 * CHECK macro that increments a failure counter; main() returns nonzero if
 * any check fails, so the canonical Release (-DNDEBUG) gate cannot pass it
 * vacuously. Reference values were hand-derived (see comments) and confirmed
 * against an independent Python computation.
 */

#include <pineforge/ta.hpp>
#include <pineforge/na.hpp>

#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #expr); \
            ++tests_failed;                                                   \
        } else {                                                             \
            ++tests_passed;                                                  \
        }                                                                   \
    } while (0)

static bool near(double a, double b, double tol = 1e-9) {
    if (is_na(a) && is_na(b)) return true;
    if (is_na(a) || is_na(b)) return false;
    return std::fabs(a - b) <= tol;
}

// --------------------------------------------------------------------
// RMA::compute na-input guard (lines 28-29).
// --------------------------------------------------------------------
// Pine ta.rma propagates na on na input *without* advancing bar_count.
// Verify: an na input mid-warmup returns na and does NOT count toward the
// seed length — the seed therefore lands one real bar later than it would
// have if the na had been counted.
static void test_rma_na_input_guard() {
    std::printf("test_rma_na_input_guard\n");

    // Period 4. Feed three real bars, then an na, then more reals.
    ta::RMA rma(4);
    CHECK(is_na(rma.compute(10.0)));   // bar_count 1
    CHECK(is_na(rma.compute(11.0)));   // bar_count 2
    CHECK(is_na(rma.compute(12.0)));   // bar_count 3
    // na input: returns na, bar_count stays at 3 (the 28-29 early return).
    CHECK(is_na(rma.compute(na<double>())));
    // Because the na did NOT advance bar_count, this real bar is only the
    // 4th counted sample -> seed fires here = mean(10,11,12,13) = 11.5.
    double seed = rma.compute(13.0);
    CHECK(near(seed, (10.0 + 11.0 + 12.0 + 13.0) / 4.0));  // 11.5

    // Control: without the na, the seed would have fired one bar earlier.
    ta::RMA ctrl(4);
    ctrl.compute(10.0);
    ctrl.compute(11.0);
    ctrl.compute(12.0);
    double ctrl_seed = ctrl.compute(13.0);  // 4th counted -> seed
    CHECK(near(ctrl_seed, 11.5));
}

// --------------------------------------------------------------------
// SMA::compute across the old 256-observation re-sum boundary.
// --------------------------------------------------------------------
// These small integer windows are exact throughout the running update.
static void test_sma_at_256_observations() {
    std::printf("test_sma_at_256_observations\n");

    ta::SMA sma(3);
    auto src = [](int i) -> double { return 1.0 + (double)(i % 50); };

    double v256 = na<double>();
    double v257 = na<double>();
    for (int i = 0; i < 260; ++i) {
        double out = sma.compute(src(i));
        if (i == 255) v256 = out;
        if (i == 256) v257 = out;
        if (i >= 2) {
            CHECK(!is_na(out));     // warmup over after 3 bars
        }
    }

    // bar 256 (i=255): window = src(253), src(254), src(255)
    //   = (253%50)+1, (254%50)+1, (255%50)+1 = 4, 5, 6 -> mean 5.0
    CHECK(near(v256, (src(253) + src(254) + src(255)) / 3.0));
    CHECK(near(v256, 5.0));
    // bar 257 (i=256): window = src(254..256) = 5, 6, 7 -> mean 6.0
    CHECK(near(v257, (src(254) + src(255) + src(256)) / 3.0));
    CHECK(near(v257, 6.0));
}

// --------------------------------------------------------------------
// WMA with an na input: no value, no number, but the bar keeps its place.
// --------------------------------------------------------------------
static void test_wma_na_input_guard() {
    std::printf("test_wma_na_input_guard\n");

    ta::WMA wma(3);
    CHECK(is_na(wma.compute(10.0)));
    CHECK(is_na(wma.compute(20.0)));
    CHECK(is_na(wma.compute(na<double>())));
    // The 3rd number gives the first value. The bar without a number shows the
    // 20 before it: window {20,20,30}, weights oldest..newest = 1,2,3.
    //   (20*1 + 20*2 + 30*3) / (1+2+3) = (20 + 40 + 90) / 6 = 150/6.
    // expectation corrected: 140/6 -> 150/6, because the weights go over the
    // bars (measured on TradingView with owned scripts, 2026-12-22).
    double v = wma.compute(30.0);
    CHECK(near(v, 150.0 / 6.0));
}

// --------------------------------------------------------------------
// HMA::compute na-input guard (lines 183-184) and HMA::recompute na-result
// guard (lines 354-355).
// --------------------------------------------------------------------
static void test_hma_na_guards() {
    std::printf("test_hma_na_guards\n");

    // compute na-guard: na input returns na immediately (lines 183-184) and
    // does not advance the inner WMA chain.
    ta::HMA hma(4);
    CHECK(is_na(hma.compute(na<double>())));
    // Subsequent real bars still warm up normally (the na was a no-op): with
    // length 4, wma_full_ needs 4 samples before any non-na, so the first
    // three reals are na.
    CHECK(is_na(hma.compute(1.0)));
    CHECK(is_na(hma.compute(2.0)));
    CHECK(is_na(hma.compute(3.0)));

    // recompute na-result guard (lines 354-355): during warmup the inner
    // wma_half_/wma_full_.recompute return na -> HMA::recompute must return
    // na. Drive a fresh HMA with one compute (so the inner buffers are
    // non-empty and recompute takes the in-place update path, not the
    // empty-buffer dispatch), then recompute while still in warmup.
    ta::HMA hma2(9);
    hma2.compute(1.0);             // inner WMA buffers now non-empty
    double r = hma2.recompute(2.0);  // still far from warmup -> inner na -> na
    CHECK(is_na(r));
}

// --------------------------------------------------------------------
// VWMA::compute sliding-window eviction (lines 213-217).
// --------------------------------------------------------------------
// Feed period+extra bars so the while-loop pops the oldest sv/v samples once
// the buffer exceeds length_. Verify the result reflects ONLY the most recent
// `length_` samples: if pop_front (and the matching sv_sum_/v_sum_ subtraction)
// did not run, stale samples would remain in the sums and the value would be
// wrong.
static void test_vwma_window_eviction() {
    std::printf("test_vwma_window_eviction\n");

    ta::VWMA vwma(3);
    // (src, vol) pairs.
    CHECK(is_na(vwma.compute(10.0, 100.0)));  // size 1 < 3 -> na
    CHECK(is_na(vwma.compute(20.0, 200.0)));  // size 2 < 3 -> na

    // size hits 3 -> first finite value, window {(10,100),(20,200),(30,300)}.
    //   sv = 1000 + 4000 + 9000 = 14000 ; v = 600 -> 14000/600.
    double v3 = vwma.compute(30.0, 300.0);
    CHECK(near(v3, 14000.0 / 600.0));

    // size would be 4 -> while-loop evicts the oldest (10,100). New window
    //   {(20,200),(30,300),(40,400)} : sv = 4000+9000+16000 = 29000 ; v = 900.
    double v4 = vwma.compute(40.0, 400.0);
    CHECK(near(v4, 29000.0 / 900.0));         // 32.2222...
    // Cross-check: if the oldest were NOT evicted the value would instead be
    // the 4-sample mean 30000/1000 = 30.0; assert we are NOT seeing that.
    CHECK(!near(v4, 30000.0 / 1000.0));

    // Another bar -> evicts (20,200). Window {(30,300),(40,400),(50,500)} :
    //   sv = 9000+16000+25000 = 50000 ; v = 1200 -> 41.6666...
    double v5 = vwma.compute(50.0, 500.0);
    CHECK(near(v5, 50000.0 / 1200.0));
    CHECK(!near(v5, (16000.0 + 25000.0 + 9000.0 + 4000.0) / (400.0 + 500.0 + 300.0 + 200.0)));
}

// --------------------------------------------------------------------
// VWMA: an addend a running sum rounded away is not lost for good.
// --------------------------------------------------------------------
// Each running sum adds the incoming value, then subtracts the evicted one.
// Beside 2^55 a double cannot hold a 2 (its neighbours are 2^55 - 4 and
// 2^55 + 8), so a sum that holds 2^55 drops the 2 it is given. Subtracting
// 2^55 later leaves 0 where the window still holds that 2. Every value below
// is an exact double, so each expected result is the window's own mean.
static bool vwma_same(double actual, double expected) {
    return is_na(expected) ? is_na(actual) : actual == expected;
}

static void test_vwma_lost_addend() {
    std::printf("test_vwma_lost_addend\n");
    const double big = 0x1p55;

    // Numerator. Unit volume, length 2, sources 2, 2, 2^55, 2, 2, 2.
    {
        ta::VWMA vwma(2);
        CHECK(is_na(vwma.compute(2.0, 1.0)));
        CHECK(vwma.compute(2.0, 1.0) == 2.0);
        // {2, 2^55} and {2^55, 2}: (2^55 + 2) / 2 rounds to 2^54.
        CHECK(vwma.compute(big, 1.0) == 0x1p54);
        CHECK(vwma.compute(2.0, 1.0) == 0x1p54);
        // {2, 2} twice. The running numerator is (2^55 + 2) - 2^55 = 0 here.
        const double first = vwma.compute(2.0, 1.0);
        const double second = vwma.compute(2.0, 1.0);
        CHECK(first == 2.0);
        CHECK(second == 2.0);
        // The same windows in an instance that never saw 2^55.
        ta::VWMA fresh(2);
        fresh.compute(2.0, 1.0);
        const double fresh_first = fresh.compute(2.0, 1.0);
        const double fresh_second = fresh.compute(2.0, 1.0);
        CHECK(vwma_same(first, fresh_first));
        CHECK(vwma_same(second, fresh_second));
    }

    // Denominator. Volumes 2, 2, 2^55, 2, 2, 2; the source of the large
    // volume is 2^-54, so the products stay small: 6, 6, 2, 6, 6, 6.
    {
        ta::VWMA vwma(2);
        CHECK(is_na(vwma.compute(3.0, 2.0)));
        CHECK(vwma.compute(3.0, 2.0) == 3.0);
        // (6 + 2) / 2^55 and (2 + 6) / 2^55.
        CHECK(vwma.compute(0x1p-54, big) == 0x1p-52);
        CHECK(vwma.compute(3.0, 2.0) == 0x1p-52);
        // {(3, 2), (3, 2)} twice: 12 / 4. The running volume sum is 0 here,
        // which the zero-volume test reads as "no volume in the window".
        CHECK(vwma.compute(3.0, 2.0) == 3.0);
        CHECK(vwma.compute(3.0, 2.0) == 3.0);
    }

    // Zero volume. 0.1 + 0.2 rounds up by 2^-55, so after both have left the
    // running volume sum is 2^-55 and the running numerator 2^-54 over a
    // window that holds no volume at all: their ratio is the stale 2.
    {
        ta::VWMA vwma(2);
        CHECK(is_na(vwma.compute(2.0, 0.1)));
        CHECK(vwma.compute(2.0, 0.2) == 2.0);
        CHECK(vwma.compute(7.0, 0.0) == 2.0);   // only (2, 0.2) has weight
        CHECK(is_na(vwma.compute(9.0, 0.0)));   // {(7, 0), (9, 0)}
        CHECK(is_na(vwma.compute(11.0, 0.0)));  // {(9, 0), (11, 0)}
        CHECK(vwma.compute(5.0, 4.0) == 5.0);   // weight is back
    }

    // A product that is not finite leaves with its pair too.
    {
        ta::VWMA vwma(2);
        vwma.compute(2.0, 1.0);
        vwma.compute(HUGE_VAL, 1.0);
        vwma.compute(2.0, 1.0);                 // {inf, 2}
        CHECK(vwma.compute(2.0, 1.0) == 2.0);   // {2, 2}
    }

    // Large products that cancel inside the window, around small ones:
    // 2^55 + 2 - 2^55 + 2 is 4. Adding the window in order loses the first 2
    // again, so the rebuilt sum takes that loss back in.
    {
        ta::VWMA vwma(4);
        vwma.compute(big, 1.0);
        vwma.compute(2.0, 1.0);
        vwma.compute(-big, 1.0);
        CHECK(vwma.compute(2.0, 1.0) == 1.0);
    }

    // The replacement of the current bar. {2, 2^55} becomes {2, 6}: the
    // running numerator is 2^55 - 2^55 + 6 = 6 where the window sums to 8.
    {
        ta::VWMA vwma(2);
        vwma.compute(2.0, 1.0);
        vwma.compute(2.0, 1.0);
        vwma.compute(big, 1.0);
        CHECK(vwma.recompute(6.0, 1.0) == 4.0);
        CHECK(vwma.compute(10.0, 1.0) == 8.0);  // {6, 10}
    }

    // A replay of the current bar starts from what the sums had lost before
    // it. {2^55, 2} holds 2^55 and is short by the 2; an 8 is added exactly,
    // so only that earlier loss tells that 2^55 + 8 - 2^55 = 8 is short.
    {
        ta::VWMA vwma(2);
        vwma.compute(2.0, 1.0);
        vwma.compute(2.0, 1.0);
        vwma.compute(big, 1.0);
        vwma.compute(2.0, 1.0);                           // {2^55, 2}
        CHECK(vwma.compute(8.0, 1.0) == 5.0);             // {2, 8}
        CHECK(is_na(vwma.recompute(na<double>(), 1.0)));  // back to {2^55, 2}
        CHECK(vwma.recompute(8.0, 1.0) == 5.0);           // {2, 8} again
    }
}

// The steps VWMA has always taken, with nothing rebuilt: add the incoming
// product and volume, subtract the evicted ones; a replacement subtracts the
// replaced value and adds the new one.
struct PlainVwma {
    int length;
    std::vector<double> products;
    std::vector<double> volumes;
    double product_sum = 0.0;
    double volume_sum = 0.0;

    explicit PlainVwma(int window_length) : length(window_length) {}
    double value() const {
        if (static_cast<int>(products.size()) < length || volume_sum == 0.0)
            return na<double>();
        return product_sum / volume_sum;
    }
    double compute(double src, double vol) {
        const double product = src * vol;
        products.push_back(product);
        volumes.push_back(vol);
        product_sum += product;
        volume_sum += vol;
        while (static_cast<int>(products.size()) > length) {
            product_sum -= products.front();
            products.erase(products.begin());
            volume_sum -= volumes.front();
            volumes.erase(volumes.begin());
        }
        return value();
    }
    double recompute(double src, double vol) {
        const double product = src * vol;
        product_sum = product_sum - products.back() + product;
        volume_sum = volume_sum - volumes.back() + vol;
        products.back() = product;
        volumes.back() = vol;
        return value();
    }
};

// On a tape of ordinary prices and volumes (decimal fractions, a volume a
// thousand times its neighbours, single zero volumes) nothing is rebuilt:
// every result has the bits of the plain running sums. No window here is
// without volume; that case is the zero-volume row of the test above.
static void test_vwma_ordinary_tape() {
    std::printf("test_vwma_ordinary_tape\n");
    for (const int length : {2, 5, 20}) {
        ta::VWMA vwma(length);
        PlainVwma plain(length);
        for (int bar = 0; bar < 400; ++bar) {
            const double src = 101.37 + ((17 * bar) % 23) * 0.41 - bar * 0.013;
            double vol = 1250.5 + ((29 * bar) % 31) * 37.25;
            if (bar % 97 == 41) vol *= 1000.0;
            if (bar % 53 == 19) vol = 0.0;
            CHECK(vwma_same(vwma.compute(src, vol), plain.compute(src, vol)));
            if (bar % 5 == 3) {
                const double again = src + 0.27;
                const double again_vol = vol * 1.5 + 0.125;
                CHECK(vwma_same(vwma.recompute(again, again_vol),
                                plain.recompute(again, again_vol)));
            }
        }
    }
}

// --------------------------------------------------------------------
// SMA::recompute on the seed bar and on an empty instance.
// --------------------------------------------------------------------
static void test_sma_recompute_guards() {
    std::printf("test_sma_recompute_guards\n");

    // Removing the third observation rewinds this instance to warm-up.
    ta::SMA sma(3);
    sma.compute(10.0);
    sma.compute(20.0);
    sma.compute(30.0);  // warmed up; value would be 20.0
    CHECK(is_na(sma.recompute(na<double>())));

    // With no compute history, recompute supplies the first observation.
    ta::SMA fresh(3);
    CHECK(is_na(fresh.recompute(7.0)));
    // The dispatched compute() did push 7.0, so continuing to warm up works.
    CHECK(is_na(fresh.compute(8.0)));
    double v = fresh.compute(9.0);  // window {7,8,9} -> mean 8.0
    CHECK(near(v, 8.0));
}

// The Pine fixtures are public examples. This kernel witness uses their
// independent missing-value oracle; it does not claim to execute Pine or to
// prove tuple storage, orders, or TradingView parity on a synthetic feed.
static std::vector<int> startup_oracle() {
    // Public case2-warmup-oracle.csv, verbatim including its final newline.
    // SHA256: ab1ad0af637bb71380d448fb1d0fa4763d86541b85fddce71198b633d2ce50a3
    static constexpr char csv[] = R"csv(bar_index,expected_hist,expected_v,expected_diff
0,na,na,na
1,na,na,na
2,na,na,na
3,na,na,na
4,na,na,na
5,na,na,na
6,na,na,na
7,na,na,na
8,na,na,na
9,na,na,na
10,na,na,na
11,na,na,na
12,na,na,na
13,na,na,na
14,na,na,na
15,na,na,na
16,na,na,na
17,na,na,na
18,na,na,na
19,na,na,na
20,na,na,na
21,na,na,na
22,na,na,na
23,na,na,na
24,na,na,na
25,na,na,na
26,na,na,na
27,na,na,na
28,na,na,na
29,na,na,na
30,na,na,na
31,na,na,na
32,na,na,na
)csv";
    std::istringstream input(csv);
    std::string line;
    if (!std::getline(input, line) ||
        line != "bar_index,expected_hist,expected_v,expected_diff") {
        throw std::runtime_error("missing or malformed startup oracle header");
    }
    std::vector<int> bars;
    while (std::getline(input, line)) {
        const int bar = static_cast<int>(bars.size());
        if (line != std::to_string(bar) + ",na,na,na") {
            throw std::runtime_error("malformed startup oracle row");
        }
        bars.push_back(bar);
    }
    // The supplied CSV contains exactly 33 contiguous observations. A short
    // or unreadable oracle is an evidence error, never a semantic failure.
    if (input.bad() || bars.size() != 33) {
        throw std::runtime_error("incomplete startup oracle");
    }
    return bars;
}

static double startup_source(int bar) {
    return 50.0 + bar / 32.0 + ((17 * bar) % 23) / 8.0;
}

static void test_recursive_startup_oracle() {
    const auto bars = startup_oracle();
    ta::MACD producer(12, 26, 9);  // lengths in the three case2 Pine probes
    for (int bar : bars) {
        const auto result = producer.compute(startup_source(bar));
        const double value = result.histogram;
        if (!is_na(value)) {
            std::fprintf(stderr,
                         "startup-oracle bar=%d hist=%.17g expected=na\n",
                         bar, value);
        }
        CHECK(is_na(value));
        CHECK(is_na(value - result.histogram));
        CHECK(!(value > 0.0));
        CHECK(!(value <= 0.0));
    }
    // Prevent an implementation that suppresses the result indefinitely.
    CHECK(std::isfinite(producer.compute(startup_source(
              static_cast<int>(bars.size()))).histogram));
}

// Numerical reference deliberately has no availability mask. It retains the
// original first-value recursion, including the signal's startup inputs.
struct RecursiveReference {
    double value = na<double>();
    double update(double src, int length) {
        if (is_na(src)) return na<double>();
        const double alpha = 2.0 / (length + 1);
        // The step ta.ema takes, value + alpha * (src - value): the doubles
        // TradingView logs for ta.ema (see test_ta_ema_step_form.cpp) follow it,
        // and the algebraically equal alpha * src + (1 - alpha) * value is one
        // unit in the last place away on many bars.
        value = is_na(value) ? src : value + alpha * (src - value);
        return value;
    }
};

static bool same_startup_value(double actual, double expected) {
    return is_na(expected) ? is_na(actual) : actual == expected;
}

static void test_recursive_stage_availability() {
    // Reversed lengths, unit stages and interrupted input distinguish stage
    // availability from a fixed calendar cutoff or a replacement EMA seed.
    const int lengths[][3] = {
        {12, 26, 9}, {2, 5, 3}, {5, 2, 1}, {1, 1, 2}, {1, 4, 1},
    };
    for (const auto& periods : lengths) {
        ta::MACD producer(periods[0], periods[1], periods[2]);
        RecursiveReference fast, slow, signal;
        int observations = 0;
        int signal_observations = 0;
        const int upstream_length =
            periods[0] > periods[1] ? periods[0] : periods[1];
        for (int bar = 0; bar < 96; ++bar) {
            const double src = bar < 2 || bar % 7 == 3
                ? na<double>() : startup_source(bar);
            const double line =
                fast.update(src, periods[0]) - slow.update(src, periods[1]);
            const double raw_signal = signal.update(line, periods[2]);
            if (!is_na(src)) ++observations;
            const bool upstream_ready = observations >= upstream_length;
            if (!is_na(src) && upstream_ready) ++signal_observations;
            const bool downstream_ready =
                signal_observations >= periods[2];
            const auto result = producer.compute(src);
            CHECK(same_startup_value(result.macd_line,
                  upstream_ready ? line : na<double>()));
            CHECK(same_startup_value(result.signal_line,
                  downstream_ready ? raw_signal : na<double>()));
            CHECK(same_startup_value(result.histogram,
                  downstream_ready ? line - raw_signal : na<double>()));
        }
    }
}

static bool same_startup_result(const ta::MACDResult& actual,
                                const ta::MACDResult& expected) {
    return same_startup_value(actual.macd_line, expected.macd_line) &&
           same_startup_value(actual.signal_line, expected.signal_line) &&
           same_startup_value(actual.histogram, expected.histogram);
}

static void test_recursive_stage_recompute() {
    // A cold or missing initial evaluation may never call the downstream
    // stage in the base. Restoring its previous bar's snapshot loses state.
    // Cover both seeding policies and every availability boundary.
    const bool previous = ta::ema_na_warmup_flag();
    for (bool average_seed : {false, true}) {
        ta::ema_na_warmup_flag() = average_seed;
        ta::MACD producer(2, 5, 3), committed(2, 5, 3);
        for (int bar = 0; bar < 48; ++bar) {
            const double final_src = bar % 11 == 8
                ? na<double>() : startup_source(bar);
            if (bar != 0) {
                producer.compute(bar % 2 == 0
                    ? na<double>() : startup_source(bar) + 9.0);
            }
            producer.recompute(na<double>());
            producer.recompute(startup_source(bar) - 4.0);
            producer.recompute(na<double>());
            const auto actual = producer.recompute(final_src);
            const auto expected = committed.compute(final_src);
            CHECK(same_startup_result(actual, expected));
        }
    }
    ta::ema_na_warmup_flag() = previous;
}

int main(int argc, char** argv) {
    // Selectors dispatch each new witness or the original
    // controls against the base without relying on a failure in another row.
    const std::string row = argc == 2 ? argv[1] : "";
    if (argc > 2 || (!row.empty() && row != "startup-oracle" &&
                    row != "stage-availability" && row != "stage-recompute" &&
                    row != "vwma-lost-addend" && row != "vwma-ordinary-tape" &&
                    row != "controls")) {
        std::fprintf(stderr, "unknown warm-up row\n");
        return 2;
    }
    try {
        if (row.empty() || row == "startup-oracle")
            test_recursive_startup_oracle();
        if (row.empty() || row == "stage-availability")
            test_recursive_stage_availability();
        if (row.empty() || row == "stage-recompute")
            test_recursive_stage_recompute();
        if (row.empty() || row == "vwma-lost-addend")
            test_vwma_lost_addend();
        if (row.empty() || row == "vwma-ordinary-tape")
            test_vwma_ordinary_tape();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "EVIDENCE ERROR: %s\n", error.what());
        return 2;
    }
    if (!row.empty() && row != "controls") return tests_failed == 0 ? 0 : 1;

    test_rma_na_input_guard();
    test_sma_at_256_observations();
    test_wma_na_input_guard();
    test_hma_na_guards();
    test_vwma_window_eviction();
    test_sma_recompute_guards();

    std::printf("\ntest_ta_ma_warmup_extra: %d passed, %d failed\n",
                tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
