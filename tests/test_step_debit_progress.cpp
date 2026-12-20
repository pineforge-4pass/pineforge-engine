#include <pineforge/native_order.hpp>

#include <iostream>

int main() {
    using namespace pineforge::native_order;
    // The last two counts below 2^53 print alike, but one step still
    // moves this balance by one representable unit.
    constexpr double step = 1e-8;
    constexpr double units = (0x1p53 - 1) * step;
    PendingDeferred pending;
    pending.total = step;
    pending.count = 1;
    double debit = 0, left = 0;
    bool exhausted = false;
    if (!WorkingRequestCore::effective_host_units_at_step(
            pending, units, &debit, &left, &exhausted, step)
        || debit != step || left != units - step || exhausted) {
        std::cerr << "Expected a one-step debit, got " << debit << '\n';
        return 1;
    }
    return 0;
}
