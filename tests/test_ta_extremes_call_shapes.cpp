#include <pineforge/source/pine_ta_length.hpp>

#include <cstdint>
#include <cstdio>

// The TradingView side of each assertion below is marked with one or more of three tags:
// [W] the call-window rule: a call site keeps its last `length` present calls, an na call leaves
//     them unchanged, and the answer is na until a present call exists. Measured on TradingView
//     with owned scripts (2026-12-02): test_ta_extremes_call_window.cpp kEveryBarRow and
//     kEveryBarVariant.
// [S] the series length reads that many present calls, even on a gap. Measured on TradingView
//     with owned scripts (2026-12-03): test_ta_extremes_call_window.cpp
//     test_sparse_range_length_forms.
// [E] no TradingView side: an engine invariant. TradingView has one na. The int and int64 na is
//     an engine sentinel that must widen to na, never to its integer value; a double holding
//     that value is present; and a replacement tick re-runs its bar from the window before it.

namespace {

bool expect(const char* type, const char* site, int bar, double got, double want) {
    if (pineforge::is_na(want) ? pineforge::is_na(got) : got == want) return true;
    std::fprintf(stderr, "FAIL %s %s bar %d: expected %.17g, got %.17g\n",
                 type, site, bar, want, got);
    return false;
}

template<class Integer>
bool sparse_calls(const char* type) {
    namespace ps = pineforge::source;
    namespace ta = pineforge::ta;
    ps::FirstCallBound<ta::Highest> high;
    ps::FirstCallBound<ta::Lowest> low;
    ps::SeriesHighest series_high;
    ps::SeriesLowest series_low;
    const auto length = [] { return 2; };
    const Integer gap = pineforge::na<Integer>();
    const double none = pineforge::na<double>();
    struct Call { Integer value; double high, low; int length; double series_high, series_low; };
    // The series length reads that many present calls, even on a gap: pine_ta_length.hpp:353.
    // Each row checks high and low [W] and series high and low [S]; a gap row also checks [E].
    const Call calls[] = {
        {gap, none, none, 2, none, none}, // [W S E] No present value after chart warmup: test_ta_extremes_call_window.cpp:7.
        {9,   9,    9,    1, 9,    9},    // [W S] One present call suffices: src/ta_extremes_volume.cpp:250.
        {4,   9,    4,    1, 4,    4},    // [W S] Skipped bars occupy no slot: test_ta_extremes_call_window.cpp:5.
        {gap, 9,    4,    2, 9,    4},    // [W S E] A gap keeps 9 and 4; growth reads both: pine_ta_length.hpp:354.
        {7,   7,    4,    3, 9,    4},    // [W S] The last two are 4 and 7; length three includes 9: pine_ta_length.hpp:354.
        {6,   6,    4,    3, 9,    4},    // [W S] With 7 withdrawn, the history is 9, 4, 6: test_ta_extremes_call_window.cpp:89.
    };
    bool ok = true;
    for (int bar = 0; bar <= 16; ++bar) {
        ta::BarContextScope chart(bar, 0);
        if (bar < 4 || bar % 2 != 0) continue;
        if (bar == 16) {
            // [E] Only integer missingness uses the minimum; this double is present: na.hpp:65.
            const double value = static_cast<double>(gap);
            ok &= expect(type, "high on finite double", bar, high.compute(length, value), 6);
            ok &= expect(type, "low on finite double", bar, low.compute(length, value), value);
            continue;
        }
        const Call& c = calls[(bar - 4) / 2];
        ok &= expect(type, "high", bar, high.compute(length, c.value), c.high);
        ok &= expect(type, "low", bar, low.compute(length, c.value), c.low);
        // Supply the series API's double source with missingness intact: pine_ta_length.hpp:68.
        const double x = ps::ta_number(c.value);
        ok &= expect(type, "series high", bar, series_high.compute(x, c.length), c.series_high);
        ok &= expect(type, "series low", bar, series_low.compute(x, c.length), c.series_low);
        if (bar == 12) {
            // [W E] A replacement tick starts before this bar: test_ta_extremes_call_window.cpp:89.
            ok &= expect(type, "high on missing tick", bar, high.recompute(length, gap), 9);
            ok &= expect(type, "low on missing tick", bar, low.recompute(length, gap), 4);
            // [S E] With 7 withdrawn and length one, only 4 is eligible: pine_ta_length.hpp:354.
            ok &= expect(type, "series high on missing tick", bar, series_high.recompute(none, 1), 4);
            ok &= expect(type, "series low on missing tick", bar, series_low.recompute(none, 1), 4);
        }
    }
    return ok;
}

}  // namespace

int main() {
    const bool narrow = sparse_calls<int>("int");
    const bool wide = sparse_calls<std::int64_t>("int64");
    return narrow && wide ? 0 : 1;
}
