#include <cmath>
#include <cstdio>

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/ta.hpp>

namespace {

struct Sample {
    double src, hi, lo;
};

Sample sample(int b) {
    if (b % 10 == 3) {
        const double missing = pineforge::na<double>();
        return {missing, missing, missing};
    }
    const double base = 1000 + (b * 37) % 101;
    return {base, base + b % 7 + 1, base - b % 5 - 1};
}

bool matches(const char* path, int bar, double actual, double expected) {
    if (actual == expected || (pineforge::is_na(actual) && pineforge::is_na(expected)))
        return true;
    std::fprintf(stderr, "FAIL %s at bar %d: expected %.17g, got %.17g\n",
                 path, bar, expected, actual);
    return false;
}

// Return the stochastic value as TradingView prints it, to ten decimal places.
double as_tradingview_prints(double value) {
    return std::round(value * 1e10) / 1e10;
}

}  // namespace

int main() {
    const double missing = pineforge::na<double>();
    struct Row {
        int bar;
        double fixed, changing;
    };
    const Row rows[] = {
        {  3, missing, missing},
        { 13, 91, 64},
        { 23, 91, 91},
        { 33, 74, 64},
        { 43, 91, 64},
        { 53, 91, 91},
        { 63, 74, 64},
        { 73, 91, 64},
        { 83, 91, 91},
        { 93, 74, 64},
        {103, 91, 64},
        {113, 91, 91},
        {123, 74, 64},
        {133, 74, 74},
        {143, 91, 91},
        {153, 74, 64},
    };
    const int count = static_cast<int>(sizeof rows / sizeof rows[0]);
    struct StochRow {
        int bar;
        double fixed, changing;
    };
    const StochRow guards[] = {
        {  2, missing,       96.1538461538},
        {  3, missing,       96.1538461538},
        {  4, 61.5384615385, 61.5384615385},
        { 12, 41.0526315789, 55.7142857143},
        { 13, 41.0526315789, 55.7142857143},
        { 14, 17.1428571429, 17.1428571429},
        { 22, 3,             4.4117647059},
        { 23, 3,             4.4117647059},
        { 24, 77,            77},
        { 32, 62.962962963,  56.5217391304},
        { 33, 62.962962963,  56.5217391304},
        { 34, 17.3913043478, 17.3913043478},
        { 42, 40.206185567,  54.1666666667},
        { 43, 40.206185567,  54.1666666667},
        { 44, 16.6666666667, 16.6666666667},
        { 52, 3.1578947368,  4.2857142857},
        { 53, 3.1578947368,  4.2857142857},
        { 54, 81.0526315789, 81.0526315789},
        { 62, 61.4457831325, 54.9295774648},
        { 63, 61.4457831325, 54.9295774648},
        { 64, 16.9014084507, 16.9014084507},
        { 72, 39.3939393939, 58.2089552239},
        { 73, 39.3939393939, 58.2089552239},
        { 74, 17.9104477612, 17.9104477612},
        { 82, 3.0927835052,  4.1666666667},
        { 83, 3.0927835052,  4.1666666667},
        { 84, 79.381443299,  79.381443299},
        { 92, 60,            53.4246575342},
        { 93, 60,            53.4246575342},
        { 94, 16.4383561644, 16.4383561644},
        {102, 41.4893617021, 56.5217391304},
        {103, 41.4893617021, 56.5217391304},
        {104, 17.3913043478, 17.3913043478},
        {112, 3.0303030303,  4.0540540541},
        {113, 3.0303030303,  4.0540540541},
        {114, 77.7777777778, 77.7777777778},
        {122, 63.75,         57.3529411765},
        {123, 63.75,         57.3529411765},
        {124, 17.6470588235, 17.6470588235},
        {132, 17.6470588235, 4.1095890411},
        {133, 17.6470588235, 4.1095890411},
        {134, 4.9019607843,  4.9019607843},
        {142, 2.9702970297,  4.347826087},
        {143, 2.9702970297,  4.347826087},
        {144, 76.2376237624, 76.2376237624},
        {152, 62.1951219512, 55.7142857143},
        {153, 62.1951219512, 55.7142857143},
        {154, 17.1428571429, 17.1428571429},
    };
    const int guard_count = static_cast<int>(sizeof guards / sizeof guards[0]);
    pineforge::ta::Range native(5);
    pineforge::ta::Stoch fixed_stoch(5);
    pineforge::source::SeriesStoch changing_stoch;
    int next_guard = 0;
    pineforge::source::PineFixedRange fixed(5);
    pineforge::source::SeriesRange changing;
    int next = 0;
    int failures = 0;
    for (int b = 0; b < 160; ++b) {
        pineforge::ta::BarContextScope chart(b, 0);
        const Sample bar = sample(b);
        const int n = b % 5 + 1;
        const double a = fixed.compute(bar.src);
        const double b_range = changing.compute(bar.src, n);
        const double native_range = native.compute(bar.src);
        const double c = fixed_stoch.compute(bar.src, bar.hi, bar.lo);
        const double d = changing_stoch.compute(bar.src, bar.hi, bar.lo, n);
        if (next_guard < guard_count && b == guards[next_guard].bar) {
            const StochRow& row = guards[next_guard++];
            // Measured on TradingView 2026-12-11: a gap holds the fixed stochastic reading.
            if (!matches("fixed stoch", b, as_tradingview_prints(c), row.fixed)) ++failures;
            // Measured on TradingView 2026-12-11: a gap holds the stochastic reading even as length changes.
            if (!matches("changing stoch", b, as_tradingview_prints(d), row.changing)) ++failures;
        }
        if (next == count || b != rows[next].bar) continue;

        // Measured on TradingView 2026-12-11: a gap keeps the previous fixed range, even during warm-up.
        if (!matches("fixed length", b, a, rows[next].fixed)) ++failures;
        // Measured on TradingView 2026-12-11: the current length selects present samples; too few give na.
        if (!matches("changing length", b, b_range, rows[next].changing)) ++failures;
        // Measured on TradingView 2026-12-11: missing input takes no slot in the fixed range.
        if (!matches("native fixed range", b, native_range, rows[next].fixed)) ++failures;
        ++next;
    }
    if (next != count) {
        std::fprintf(stderr, "NOT COMPARED range rows: expected %d, reached %d\n", count, next);
        return 1;
    }
    if (next_guard != guard_count) {
        std::fprintf(stderr, "NOT COMPARED stoch rows: expected %d, reached %d\n", guard_count, next_guard);
        return 1;
    }
    return failures ? 1 : 0;
}
