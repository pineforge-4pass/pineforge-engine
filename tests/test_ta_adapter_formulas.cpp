#include "ta_na_recompute_cases.hpp"

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/math.hpp>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <stdexcept>
#include <string>

using namespace pineforge;

namespace {

const double missing = na<double>();

// Compare the answer both on arrival and after withdrawing a different
// value on the same bar. The next bar must inherit only the final input.
template<class Indicator, class... Args>
void sample(const char* name, int bar, Indicator& indicator, double src, double want,
            Args... args) {
    const auto expect = [&](const char* call, double got) {
        if (std::isnan(want) ? std::isnan(got) : std::fabs(got - want) <= 1e-9) return;
        std::fprintf(stderr, "FAIL %s %s bar %d: got %.17g, want %.17g\n",
                     name, call, bar, got, want);
        ++ta_na_cases::failures;
    };
    expect("compute", indicator.compute(src, args...));
    indicator.recompute(std::isnan(src) ? 17.0 : missing, args...);
    expect("recompute", indicator.recompute(src, args...));
}

struct Bar {
    double src, total, rsi, cmo;
};

template<std::size_t N>
void changes(const Bar (&bars)[N], int length) {
    ta::Cum total;
    ta::RSI rsi(length);
    source::PineFixedRsi fixed(length);
    ta::CMO cmo(length);
    source::SeriesCmo series;
    int i = 0;
    for (const auto& bar : bars) {
        sample("cum", i, total, bar.src, bar.total);
        sample("rsi", i, rsi, bar.src, bar.rsi);
        sample("fixed rsi", i, fixed, bar.src, bar.rsi);
        sample("cmo", i, cmo, bar.src, bar.cmo);
        sample("series cmo", i, series, bar.src, bar.cmo, length);
        ++i;
    }
}

void source_gaps() {
    // TradingView values for (11*i*i + 17*i) % 101 + 1, with every third
    // source missing. The fifth adjacent pair ends on bar 13.
    const double n = missing;
    const Bar regular[] = {
        // source, cumulative sum, RSI, CMO
        { 1,   1, n, n}, {29,  30, n, n}, {n, n, n, n},
        {50,  80, n, n}, {43, 123, n, n}, {n, n, n, n},
        {95, 218, n, n}, {53, 271, n, n}, {n, n, n, n},
        {35, 306, n, n}, {59, 365, n, n}, {n, n, n, n},
        {72, 437, n, n},
        {61, 498, 46.4285714286, -42.8571428571},
        { n,   n, n,             -42.8571428571},
        { 4, 502, n,            -100},
        {59, 561, 66.8049792531,  -4.347826087},
        { n,   n, n,              -4.347826087},
        {33, 594, n,              -4.347826087},
        {53, 647, 71.6981132075,  17.1875},
        { n,   n, n,              17.1875},
        {58, 705, n,             -45.2054794521},
        {43, 748, 62.9929417859, -13.0434782609},
        { n,   n, n,             -13.0434782609},
        {79, 827, n,            -100},
    };
    changes(regular, 5);

    // The same source with isolated gaps and then three in a row.
    const Bar irregular[] = {
        { n,   n, n, n}, {29,  29, n, n}, {79, 108, n, n},
        {50, 158, n, n}, {43, 201, n, n}, {58, 259, n, n},
        { n,   n, n, n}, {53, 312, n, n},
        {33, 345, 53.7190082645, -57.7464788732},
        {35, 380, 54.6558704453, -53.4246575342},
        {59, 439, 65.2173913043,  -1.8867924528},
        { n,   n, n,              -1.8867924528},
        {72, 511, n,              -1.8867924528},
        {61, 572, 57.5391728744,  -8.7719298246},
        {72, 644, 62.9863223302,   6.0606060606},
        { 4, 648, 31.630683309,  -75.5555555556},
        {59, 707, 54.5207300364,  -8.9655172414},
        { n,   n, n,              -8.9655172414},
        {33, 740, n,              -8.9655172414},
        {53, 793, 60.5276967772,  -2.5974025974},
        { n,   n, n,              -2.5974025974},
        { n,   n, n,             -59.595959596},
        { n,   n, n,             -59.595959596},
        {50, 843, n,             -59.595959596},
        {79, 922, 68.1520249629, -40.206185567},
    };
    changes(irregular, 5);

    // The first two changes (+2, -1) seed the averages at 1 and 1/2.
    // After the gap only the last -1 counts: 1/2 and 3/4 give RSI 40.
    const Bar short_rsi[] = {
        {1, 1, n, n}, {3, 4, n, n}, {2, 6, 200.0/3, 100.0/3},
        {n, n, n, -100}, {4, 10, n, -100}, {3, 13, 40, -100},
    };
    changes(short_rsi, 2);
    // Only adjacent prices can seed an average of an average.
    const Bar leading[] = {
        {n, n, n, n}, {n, n, n, n}, {1, 1, n, n}, {3, 4, n, n},
        {2, 6, 200.0/3, 100.0/3},
    };
    changes(leading, 2);
    const Bar isolated[] = {
        {1, 1, n, n}, {n, n, n, n}, {2, 3, n, n}, {n, n, n, n}, {3, 6, n, n},
    };
    changes(isolated, 2);
    ta::Cum total;
    const double src[] = {n, 2, n, 3};
    const double sums[] = {n, 2, n, 5};
    for (int i = 0; i < 4; ++i) sample("running sum", i, total, src[i], sums[i]);
}

void flow_gaps() {
    const double n = missing;
    const double src[] = {3, 4, 2, n, 5, 4, 6};
    // Three changes by bar 5. At bar 6 the sums are 2 up and 2+1 down.
    const double momentum[] = {n, n, n, n, n, -100, -20};
    ta::CMO cmo(3);
    source::SeriesCmo series_cmo;
    // Changing length on the gap reaches back to the first flow of 3.
    // After it, 5*3 enters both sums. The final window adds 4*5 below
    // and 6*7 above, giving (15+42)/(15+42+15+20).
    const int lengths[] = {2, 1, 2, 3, 2, 3, 3};
    const double volumes[] = {1, 1, 1, 2, 3, 5, 7};
    const double weighted[] = {n, 100, 400.0/6, 700.0/12, 1500.0/32, 1500.0/52, 5700.0/92};
    const double moves[] = {n, 100, -100.0/3, n, -100, -100, -20};
    source::SeriesMfi variable_mfi;
    source::SeriesCmo variable_cmo;
    for (int i = 0; i < 7; ++i) {
        sample("short cmo", i, cmo, src[i], momentum[i]);
        sample("short series cmo", i, series_cmo, src[i], momentum[i], 3);
        sample("changing cmo", i, variable_cmo, src[i], moves[i], lengths[i]);
        sample("changing mfi", i, variable_mfi, src[i], weighted[i], volumes[i], lengths[i]);
    }

    // The first price and each price just after a gap have no change.
    // With unit volumes, the last window has 5+6 up and 5+4 down.
    const auto flows = [](int length, std::initializer_list<double> prices,
                          std::initializer_list<double> values, double volume = 1.0) {
        if (prices.size() != values.size()) {
            std::fprintf(stderr, "MFI NOT COMPARED: %zu sources, %zu expectations\n",
                         prices.size(), values.size());
            ++ta_na_cases::failures;
            return;
        }
        ta::MFI native(length);
        source::PineFixedMfi fixed(length);
        source::SeriesMfi series;
        int i = 0;
        auto value = values.begin();
        for (double price : prices) {
            // The native form waits for a prior bar before its first window.
            sample("native mfi", i, native, price, i < length ? missing : *value, volume);
            sample("fixed mfi", i, fixed, price, *value, volume);
            sample("series mfi", i, series, price, *value, volume, length);
            ++value;
            ++i;
        }
    };
    flows(3, {3, 4, 2, n, 5, 4, 6},
          {n, n, 700.0/12, 700.0/12, 900.0/16, 500.0/16, 55});
    // The fifth flow gives 2+4+3+5 up and 2+3+1 down.
    flows(5, {2, 4, n, 3, 5, 1}, {n, n, n, n, n, 70});
    flows(2, {3, n, 6, 2}, {n, n, 50, 600.0/14});
    // A zero lower sum still gives 100 if the upper flow overflows.
    flows(2, {0, 1e308}, {n, 100}, 3);
    // Above any other lower sum an overflow leaves no value (TradingView).
    // The first flow counts on both sides: 1e308 + 9e307 overflows below
    // when the price falls and above when it rises.
    flows(2, {1e308, 9e307}, {n, n});
    flows(2, {9e307, 1e308}, {n, n});
    // The same rule in a later window: 1e308 + 1.1e308 above a fall of 1,
    // then 1e308 + 9e307 below a rise of 1.1e308.
    flows(3, {1, 2, 1, 1e308, 1.1e308}, {n, n, 60, 100, n});
    flows(3, {1, 2, 1.1e308, 1e308, 9e307}, {n, n, 100, 1100.0/21, n});
}

}  // namespace

int main() {
    source_gaps();
    flow_gaps();
    const double gap = na<double>();
    const auto check = [](const char* name, double got, double want) {
        ta_na_cases::expect(name, "formula", "result", got, want);
    };
    source::PineDmiReference dmi(1, 1);
    dmi.compute(7, 5, 6);
    check("direction", dmi.compute(10, 8, gap).diplus, gap);
    source::PineSar sar(0.125, 0.125, 0.5);
    sar.compute(12, 8, 10);
    sar.compute(14, 11, 12);
    check("reversal", sar.compute(13, 7, gap), gap);

    source::SeriesMfi money;
    money.compute(10, 1, 1);
    money.compute(gap, 2, 1);
    money.compute(8, 3, 1);
    // expectation corrected: 0 -> 100*24/54, because 8*3 enters both sums after a gap.
    check("flow", money.compute(6, 1, 2), 100.0 * 24 / (24 + 24 + 6));
    source::SeriesCmo momentum;
    momentum.compute(gap, 1);
    momentum.compute(4, 1);
    // expectation corrected: 100 -> na, because 4 to 6 is only the first change.
    check("movement", momentum.compute(6, 2), gap);
    source::SeriesRising rise;
    source::SeriesFalling fall;
    for (double x : {1, 2, 3}) {
        rise.compute(x, 1);
        fall.compute(-x, 1);
    }
    // expectation corrected: 0 -> 1, because an na keeps the two moves counted
    // before it. Recorded on TradingView.
    check("rising", rise.compute(gap, 2), 1);
    check("falling", fall.compute(gap, 2), 1);
    constexpr long long length = -2000000000000000LL;
    std::string message;
    try {
        source::SeriesHighest{}.compute(5, static_cast<double>(length));
    } catch (const std::runtime_error& error) {
        message = error.what();
    }
    check("negative period", message.find("(-1000000000000000)") != std::string::npos, 1);

    std::string oscillator_message;
    try {
        source::SeriesCmo{}.compute(5, static_cast<double>(length));
    } catch (const std::runtime_error& error) {
        oscillator_message = error.what();
    }
    check("oscillator length", oscillator_message.find("(-1000000000000000)") != std::string::npos, 1);

    source::SeriesMathSum variable;
    math::Sum fixed(2);
    for (double x : {2, 8}) {
        variable.compute(x, 1);
        fixed.compute(x);
    }
    check("rewindow on gap", variable.compute(gap, 2), fixed.compute(gap));
    variable.compute(6, 2);
    fixed.compute(6);
    check("withdraw latest term", variable.recompute(gap, 2), fixed.recompute(gap));
    return ta_na_cases::failures != 0;
}
