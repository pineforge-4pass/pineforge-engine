#include "ta_na_recompute_cases.hpp"

int main() {
    // -6 does not fall below -8; -8 falls below -6. An na keeps the fall from -2
    // to -8, and so does the -8 right behind it.
    // expectation corrected: 0 -> 1 on the na and 0 -> 1 on the value behind it,
    // because only two calls in a row that both have a value move the count.
    // Recorded on TradingView.
    ta_na_cases::transitions("falling", [] { return pineforge::ta::Falling(1); },
        {-2, -8}, -6, -8, 1, 0, 1, 1);
    return ta_na_cases::failures != 0;
}
