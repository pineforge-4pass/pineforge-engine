#include "ta_na_recompute_cases.hpp"

int main() {
    // For four inputs a,b,c,d the last WMA receives
    // 2*(c+2d)/3 - (a+2b+3c+4d)/10. On 1..7 these inputs are
    // 13/3, 16/3, 19/3, 22/3: the two-point weighted means end at 6, 7.
    // Without the 6 its bar shows the 5 before it, and in the last WMA the 16/3.
    // 4,5,5,7 give 209/30, and (16/3 + 2*209/30)/3 is 289/45.
    // expectation corrected: 298/45 -> 289/45, because a bar without a number keeps
    // its place (measured on TradingView with owned scripts, 2026-12-22).
    ta_na_cases::transitions("hma", [] { return pineforge::ta::HMA(4); },
        {1, 2, 3, 4, 5}, 6, 7, pineforge::na<double>(), 6, 7, 289.0 / 45);
    return ta_na_cases::failures != 0;
}
