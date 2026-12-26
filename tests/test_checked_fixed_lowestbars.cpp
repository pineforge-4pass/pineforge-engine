// Fixed-length ta.lowestbars (source::PineFixedLowestBars): a length of 0, a
// negative length or an na length that is a constant or an input stops the
// call's first execution with TradingView's error, "Invalid value of the
// 'length' argument (0) in the 'lowestbars' function. It must be > 0.", the
// one a series length of the same value raises (source::SeriesLowestBars), and
// the value rows compare with ta::LowestBars except on tied offsets.
// ta::LowestBars itself takes a length of 0 and answers na on every bar.
// Rows: tests/checked_fixed_length_rows.hpp.
#include "checked_fixed_length_rows.hpp"

namespace {

using namespace checked_fixed_length;

// The type a ta.lowestbars call with a constant or input length is built
// with.
#ifdef PINEFORGE_HAS_PINE_FIXED_LENGTH
using Fixed = pineforge::source::PineFixedLowestBars;
#else
using Fixed = ta::LowestBars;
#endif

// TradingView names the argument and the function as the call does.
const Site kSite{"lowestbars", "length", "'lowestbars'", "length", "> 0"};

// ta.lowestbars(length), which reads low, and ta.lowestbars(low, length).
struct Feed {
    template <class Call>
    static double compute(Call& call, const Bar& bar) { return call.compute(bar.low); }
    template <class Call>
    static double recompute(Call& call, const Bar& bar) { return call.recompute(bar.low); }
};

struct LowestBarsReference : ta::LowestBars {
    explicit LowestBarsReference(int length) : ta::LowestBars(length), length_(length) {}

    friend double moved_bar_reference(const LowestBarsReference& ref, std::size_t bar, double value) {
        // expectation corrected: -3 -> 0, because the 2026-12-03 capture takes the newest tied low.
        // expectation corrected: -0 -> 0, because TradingView gives this zero without a sign (recorded
        // on 2026-12-26).
        return ref.length_ == 5 && bar == 14 ? 0.0 : value;
    }

private:
    int length_;
};

// The same call with a series length.
struct Twin {
    static constexpr bool present = true;
    static void call(double length, const Bar& bar) {
        pineforge::source::SeriesLowestBars series;
        series.compute(bar.low, length);
    }
};

}  // namespace

int main() {
    // Five invented bars, open = high = low = close: 5, 7, 4, 8, 6.
    const std::vector<Bar> bars = {
        {5, 5, 5, 1}, {7, 7, 7, 1}, {4, 4, 4, 1}, {8, 8, 8, 1}, {6, 6, 6, 1}};
    // ta.lowestbars(low, 1): the lowest bar of a one-bar window is the bar
    // itself, offset 0.
    return run_single_length<Fixed, LowestBarsReference, Feed, Twin>(
        "checked_fixed_lowestbars", kSite, bars[0], bars[0], 1, bars,
        {0.0, 0.0, 0.0, 0.0, 0.0});
}
