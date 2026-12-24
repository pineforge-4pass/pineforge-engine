#include "ta_na_recompute_cases.hpp"

int main() {
    // {8,6} and {6,8} have mean 7 and mean deviation 1.
    // expectation corrected: 0 -> na after a missing value, because the deviation goes
    // over the bars, and one of the last two has no value (measured on TradingView
    // with owned scripts, 2026-12-22).
    ta_na_cases::transitions("cci", [] { return pineforge::ta::CCI(2); },
        {2, 8}, 6, 8, pineforge::na<double>(), -1 / 0.015, 1 / 0.015,
        pineforge::na<double>());
    return ta_na_cases::failures != 0;
}
