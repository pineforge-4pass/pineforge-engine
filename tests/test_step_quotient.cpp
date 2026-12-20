// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <limits>

using pineforge::order_action::SizeDecimal;
using Count = std::int64_t;

// A representable quotient needs only integer arithmetic, even when
// the next decimal digit comes from a remainder.
static_assert(SizeDecimal{1, 0}.whole<Count>({3, -3}) == 333);
static_assert(SizeDecimal{999, -3}.whole<Count>({25, -2}) == 3);
static_assert(SizeDecimal{92233720368547758ULL, 2}.whole<Count>({1, 0})
              == std::numeric_limits<Count>::max() - 7);

int main() {
    // Across the boundary the unit limit still sees the complete decimal
    // quotient, rounded once, even when the count itself does not fit.
    double overflow = 0;
    if (SizeDecimal{92233720368547759ULL, 2}.whole<Count>({1, 0}, &overflow)
        || overflow != 0x1p63) return 1;
    if (SizeDecimal{1, 0}.whole<Count>({3, -23}, &overflow)
        || overflow != 33333333333333333333333.0) return 1;
    if (SizeDecimal{1, 0}.whole<Count>({3, -23})) return 1;
}
