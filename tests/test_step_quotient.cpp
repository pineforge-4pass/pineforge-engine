// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_action.hpp>

#include <charconv>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <string>

using pineforge::order_action::SizeDecimal;
using Count = std::int64_t;

// A representable quotient needs only integer arithmetic, even when
// the next decimal digit comes from a remainder.
static_assert(SizeDecimal{1, 0}.whole<Count>({3, -3}) == 333);
static_assert(SizeDecimal{999, -3}.whole<Count>({25, -2}) == 3);
static_assert(SizeDecimal{92233720368547758ULL, 2}.whole<Count>({1, 0})
              == std::numeric_limits<Count>::max() - 7);

namespace {

struct Quotient {
    std::optional<Count> count;
    double overflow = -1;
    double covering = -1;

    bool operator==(const Quotient& other) const {
        return count == other.count && overflow == other.overflow && covering == other.covering;
    }
};

Quotient whole(const SizeDecimal& amount, const SizeDecimal& grid) {
    Quotient result;
    result.count = amount.whole<Count>(grid, &result.overflow, &result.covering);
    return result;
}

// The reference appends one zero at a time.
Quotient by_digits(const SizeDecimal& amount, const SizeDecimal& grid) {
    Quotient result;
    auto dividend = amount.digits;
    for (int p = amount.power; p < grid.power; ++p) dividend /= 10;
    constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<Count>::max());
    auto count = dividend / grid.digits;
    auto remainder = dividend % grid.digits;
    int p = grid.power;
    for (; p < amount.power && count <= maximum; ++p) {
        const auto next = remainder * 10;
        const auto digit = next / grid.digits;
        if (count > (maximum - digit) / 10) break;
        count = count * 10 + digit;
        remainder = next % grid.digits;
    }
    if (p >= amount.power && count <= maximum) {
        result.covering = static_cast<double>(count + (amount.power < grid.power || remainder));
        result.count = static_cast<Count>(count);
        return result;
    }
    auto text = std::to_string(count);
    for (; p < amount.power; ++p) {
        remainder *= 10;
        text += static_cast<char>('0' + remainder / grid.digits);
        remainder %= grid.digits;
    }
    std::from_chars(text.data(), text.data() + text.size(), result.overflow);
    return result;
}

bool same(const SizeDecimal& amount, const SizeDecimal& grid) {
    if (whole(amount, grid) == by_digits(amount, grid)) return true;
    std::cerr << amount.digits << 'e' << amount.power << " in steps of " << grid.digits << 'e'
              << grid.power << '\n';
    return false;
}

} // namespace

int main() {
    // Across the boundary the unit limit still sees the complete decimal
    // quotient, rounded once, even when the count itself does not fit.
    double overflow = 0;
    if (SizeDecimal{92233720368547759ULL, 2}.whole<Count>({1, 0}, &overflow)
        || overflow != 0x1p63) return 1;
    if (SizeDecimal{1, 0}.whole<Count>({3, -23}, &overflow)
        || overflow != 33333333333333333333333.0) return 1;
    if (SizeDecimal{1, 0}.whole<Count>({3, -23})) return 1;

    // A shortest decimal has up to seventeen digits.
    std::mt19937_64 random(1);
    const auto digits = [&] {
        std::uint64_t limit = 10;
        for (auto more = random() % 17; more; --more) limit *= 10;
        return 1 + random() % (limit - 1);
    };
    for (int power = -30; power <= 30; ++power) {
        for (int step = -30; step <= 30; ++step) {
            // Steps such as 0.01, 3, 0.25, 0.0125 and any other.
            for (const std::uint64_t divisor : {std::uint64_t{1}, std::uint64_t{3},
                                                std::uint64_t{25}, std::uint64_t{125}, digits()}) {
                const SizeDecimal grid{divisor, step};
                for (const auto amount : {std::uint64_t{0}, std::uint64_t{1}, digits(), digits()})
                    if (!same({amount, power}, grid)) return 1;

                // The largest amount whose count fits, and the one after it.
                std::uint64_t low = 0, high = std::numeric_limits<std::uint64_t>::max();
                if (whole({high, power}, grid).count) low = high;
                while (high - low > 1) {
                    const auto middle = low + (high - low) / 2;
                    (whole({middle, power}, grid).count ? low : high) = middle;
                }
                if (!same({low, power}, grid) || !same({high, power}, grid)) return 1;
            }
        }
    }
}
