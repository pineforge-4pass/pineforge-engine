#include "../src/engine_internal.hpp"

#include <iostream>

int main() {
    // The last two counts below 2^53 print alike, but one step still
    // moves this balance by one representable unit.
    constexpr double step = 1e-8;
    constexpr double units = (0x1p53 - 1) * step;
    const auto cut = pineforge::internal::balance_after(units, step, step);
    if (!cut || cut->deducted != step || cut->left != units - step) {
        std::cerr << "Expected a one-step debit, got " << (cut ? cut->deducted : 0) << '\n';
        return 1;
    }
    return 0;
}
