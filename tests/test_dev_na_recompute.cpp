#include "ta_na_recompute_cases.hpp"

int main() {
    // Both values lie one away from the mean of {8,6}.
    // expectation corrected: 0 -> na after a missing value, because the distances go
    // over the bars, and one of the last two has none (measured on TradingView with
    // owned scripts, 2026-12-22).
    ta_na_cases::transitions("dev", [] { return pineforge::ta::Dev(2); },
        {2, 8}, 6, 8, pineforge::na<double>(), 1, 1, pineforge::na<double>());
    return ta_na_cases::failures != 0;
}
