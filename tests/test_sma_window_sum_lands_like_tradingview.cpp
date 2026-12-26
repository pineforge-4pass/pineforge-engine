// Regression pin: the window sum lands where TradingView's does.
//
// ta.sma and math.sum add a window's doubles one after the other, keep what
// each addition rounds away, and add all of that once at the end. So the sum
// is that of the doubles, rounded once. The mean is this sum over the length.
//
// The last 20 closes below sum to 247.8 in decimal, and their mean is 12.39.
// As doubles they are a little less together, by 2.6 times 2^-49. That is
// enough to put the rounded sum ONE binary64 step under 247.8, and the mean one
// step under 12.39. So this pins the binary64 results, not the decimal ones: a
// change to the summation (order, compensation, contraction) that moved them
// would move the engine away from TradingView on ties like this one. A plain
// running sum ends two steps above 247.8, from the oldest close on as well as
// from the newest. The closes are made up.
#include <pineforge/math.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cmath>
#include <cstdio>

#if __has_include("fixtures/sma_window_sum/closes.hpp")
#include "fixtures/sma_window_sum/closes.hpp"
#define PF_MORE_CLOSES 1
#else
#define PF_MORE_CLOSES 0
#endif

namespace {
constexpr int length = 20;
using Closes = std::array<double, length + 2>;
constexpr Closes made_up{
    12.36, 12.37, 12.37, 12.34, 12.37, 12.40, 12.43, 12.43,
    12.40, 12.37, 12.43, 12.40, 12.43, 12.45, 12.43, 12.40,
    12.37, 12.34, 12.37, 12.33, 12.34, 12.40,
};

bool check_equal(const char* list, const char* row, double actual, double expected) {
    if (actual == expected) {
        std::printf("PASS %s, %s: %.17g\n", list, row, actual);
        return true;
    }
    std::printf("FAIL %s, %s: got %.17g expected %.17g\n", list, row, actual, expected);
    return false;
}

// The numbers are the decimal ones: the mean of the first 20 closes, and the
// mean and the sum of the last 20.
bool lands(const char* list, const Closes& closes, double first_mean, double last_mean,
           double last_sum) {
    pineforge::ta::SMA control(length);
    double mean = 0.0;
    for (int i = 0; i < length; ++i) mean = control.compute(closes[i]);
    // No tie: the engine and TradingView both read the decimal mean.
    if (!check_equal(list, "first SMA", mean, first_mean)) return false;

    pineforge::ta::SMA sma(length);
    pineforge::math::Sum sum(length);
    double total = 0.0;
    for (int i = 0; i < length; ++i) {
        mean = sma.compute(closes[i + 2]);
        total = sum.compute(closes[i + 2]);
    }
    // One binary64 step under the decimal values.
    const bool mean_ok = check_equal(list, "last SMA", mean, std::nextafter(last_mean, 0.0));
    const bool sum_ok = check_equal(list, "last Sum", total, std::nextafter(last_sum, 0.0));
    return mean_ok && sum_ok;
}
}  // namespace

int main() {
    // expectation corrected: the means and the sum of the old closes -> those below,
    // because the closes are made up.
    bool ok = lands("made up", made_up, 12.3895, 12.39, 247.8);
#if PF_MORE_CLOSES
    using namespace sma_window_sum;
    ok = lands("closes.hpp", closes, first_mean, last_mean, last_sum) && ok;
#endif
    return ok ? 0 : 1;
}
