#include <pineforge/order_action.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <string>

namespace {
namespace reference {
// The conversion and cut that include/pineforge/order_action.hpp:31-46,71-93
// had before this change. Only the quantity calculation uses the other member.
struct SizeDecimal {
    std::uint64_t digits = 0;
    int power = 0;

    explicit SizeDecimal(double value) noexcept {
        char text[32];
        const auto end = std::to_chars(text, text + sizeof text, value,
                                       std::chars_format::scientific).ptr;
        const auto e = std::find(text, end, 'e');
        std::from_chars(e + (e[1] == '+' ? 2 : 1), end, power);
        for (auto p = text; p != e; ++p) {
            if (*p == '.') continue;
            digits = digits * 10 + (*p - '0');
            if (p != text) --power;
        }
    }
};

// Cut the shortest decimal, including a tie whose double lies just
// below the decimal halfway point. Keep all whole currency digits.
inline double rounded_money(double value, double digits = 10) noexcept {
    if (!std::isfinite(value) || value == 0.0) return value;
    const SizeDecimal amount(std::abs(value));
    int length = 1;
    for (auto n = amount.digits; n >= 10; n /= 10) ++length;
    // With no precision declared, fmin keeps the full decimal length.
    const int precision = static_cast<int>(std::fmin(digits, length));
    const int keep = std::max(precision, length + amount.power);
    if (length <= keep) return value;
    std::uint64_t divisor = 1;
    for (int i = keep; i < length; ++i) divisor *= 10;
    const auto leading = (amount.digits + divisor / 2) / divisor;
    char text[32];
    // A 64-bit count has at most 20 digits. This leaves room for the exponent.
    auto end = std::to_chars(text, text + 20, leading).ptr;
    *end++ = 'e';
    end = std::to_chars(end, text + sizeof text, amount.power + length - keep).ptr;
    double rounded = 0;
    std::from_chars(text, end, rounded);
    return std::copysign(rounded, value);
}
} // namespace reference

std::uint64_t bits(double value) {
    std::uint64_t word;
    static_assert(sizeof word == sizeof value);
    std::memcpy(&word, &value, sizeof word);
    return word;
}

struct Sweep {
    int checked = 0;
    int mismatches = 0;

    void check(double value) {
        const auto expected = bits(reference::rounded_money(value));
        const auto actual = bits(pineforge::order_action::rounded_money(value));
        ++checked;
        if (expected != actual && ++mismatches == 1)
            std::cerr << "First mismatch at " << std::hexfloat << value << std::hex
                      << " (bits " << bits(value) << "): expected " << expected
                      << ", got " << actual << '\n';
    }

    void both(double value) {
        check(value);
        check(-value);
    }

    bool around(const std::string& decimal) {
        const char* end = decimal.data() + decimal.size();
        double value = 0;
        const auto parsed = std::from_chars(decimal.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !(value > 0)) {
            std::cerr << "NOT COMPARED: expected a positive double for " << decimal
                      << ", got " << value << '\n';
            return false;
        }
        both(value);
        both(std::nextafter(value, 0.0));
        both(std::nextafter(value, std::numeric_limits<double>::infinity()));
        return true;
    }
};
} // namespace

int main() {
    using Limits = std::numeric_limits<double>;
    Sweep sweep;
    for (double value : {0.0, Limits::min(), Limits::denorm_min(), Limits::max(),
                         Limits::quiet_NaN(), Limits::infinity()})
        sweep.both(value);

    // At exponent e the step is 10^(e - 9), capped at one whole unit.
    // Read the ties directly so scaling cannot shift them by a bit.
    for (int e = -323; e <= 308; ++e) {
        if (!sweep.around("1e" + std::to_string(e))) return 1;
        if (e <= 9) {
            for (const char* tie : {"1.0000000005e", "1.2345678905e", "9.9999999995e"})
                if (!sweep.around(tie + std::to_string(e))) return 1;
        } else if (e <= 15) {
            if (!sweep.around("1" + std::string(e, '0') + ".5")) return 1;
        }
    }
    if (!sweep.around("4503599627370495.5")) return 1;

    // Near the bottom of the range, consecutive doubles can skip several
    // possible last digits of a decimal tie. Vary the retained digits too.
    for (int i = 0; i < 10'000; ++i)
        if (!sweep.around(std::to_string(1'000'000'000 + i) + "5e-324")) return 1;

    std::mt19937_64 random(73427);
    for (int i = 0; i < 1'000'000; ++i) {
        const std::uint64_t word = random();
        double value;
        std::memcpy(&value, &word, sizeof value);
        sweep.check(value);
    }
    std::cout << "Values checked: " << sweep.checked << ", mismatches: " << sweep.mismatches << '\n';
    return sweep.mismatches == 0 ? 0 : 1;
}
