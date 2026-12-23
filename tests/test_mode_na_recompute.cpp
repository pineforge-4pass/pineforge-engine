#include "ta_na_recompute_cases.hpp"

int main() {
    // Each pair ties on frequency. The smaller of {8,6}, {6,10}, {8,10} wins.
    // expectation corrected: na -> 2, because a gap leaves {2,8} tied.
    ta_na_cases::transitions("mode", [] { return pineforge::ta::Mode(2); },
        {2, 8}, 6, 10, 2, 6, 6, 8);
    return ta_na_cases::failures != 0;
}
