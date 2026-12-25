#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cfenv>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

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

// The same cut for one to fourteen digits, its scale found by halves among
// all exact powers of ten.
inline double searched_money(double value, int precision) noexcept {
    using namespace pineforge::order_action::money_detail;
    if (value == 0.0) return value;
    const double amount = std::abs(value);
    if (amount >= 0x1p52) return value;
    const double first = powers[static_cast<std::size_t>(precision - 1)];
    if (amount >= first) return std::round(value);
    auto low = powers.begin() + 1;
    auto scale = powers.end();
    double scaled = 0;
    while (low != scale) {
        const auto mid = low + (scale - low) / 2;
        const double product = amount * *mid;
        if (product < first) low = mid + 1;
        else {
            scale = mid;
            scaled = product;
        }
    }
    if (scale == powers.end()) return std::copysign(rounded_fraction(amount, precision), value);
    const double units = std::floor(scaled);
    const double up = amount >= (units + 0.5) / *scale;
    return std::copysign((units + up) / *scale, value);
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

    void compare(double value, std::uint64_t expected, std::uint64_t actual) {
        ++checked;
        if (expected != actual && ++mismatches == 1)
            std::cerr << "First mismatch at " << std::hexfloat << value << std::hex
                      << " (bits " << bits(value) << "): expected " << expected
                      << ", got " << actual << '\n';
    }

    void check(double value) {
        compare(value, bits(reference::rounded_money(value)),
                bits(pineforge::order_action::rounded_money(value)));
    }

    void search(double value, int digits) {
        for (const double amount : {value, -value})
            compare(amount, bits(reference::searched_money(amount, digits)),
                    bits(pineforge::order_action::rounded_money(amount, digits)));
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

    constexpr int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};

    // A percentage fee as a fill asks for it: a price on its tick, a size, a rate.
    std::vector<double> fees;
    constexpr double ticks[] = {0.01, 0.25, 0.1, 0.00001, 0.0001, 1};
    constexpr double lots[] = {1, 0.001, 100, 0.00000001};
    for (int i = 0; i < 500'000; ++i) {
        const std::uint64_t word = random();
        const double price = double(word % 1'000'000 + 1) * ticks[(word >> 20) % 6];
        const double units = double((word >> 24) % 5'000 + 1) * lots[(word >> 40) % 4];
        fees.push_back(price * units * (i % 2 ? 0.0005 : double((word >> 44) % 100 + 1) * 0.00001));
    }
    for (const int mode : modes) {
        if (std::fesetround(mode)) return 1;
        for (const double fee : fees) sweep.search(fee, 10);
    }
    if (std::fesetround(FE_TONEAREST)) return 1;

    // Try both sides of every power of two and of ten and of a tie in the
    // last digit kept, down to amounts whose scale is no exact power of ten.
    for (int digits = 1; digits <= 14; ++digits) {
        std::vector<double> amounts;
        const auto near = [&](double value) {
            amounts.insert(amounts.end(), {std::nextafter(value, 0.0), value,
                                           std::nextafter(value, Limits::infinity())});
        };
        for (int e = -90; e <= 51; ++e) near(std::ldexp(1.0, e));
        for (int e = -28; e <= 15; ++e) {
            near(std::strtod(("1e" + std::to_string(e)).c_str(), nullptr));
            for (const char fill : {'0', '3', '9'}) {
                const std::string tie = "7." + std::string(digits - 1, fill) + "5e";
                near(std::strtod((tie + std::to_string(e)).c_str(), nullptr));
            }
        }
        for (int i = 0; i < 20'000; ++i) {
            const double digits_of_one = 1.0 + std::ldexp(double(random() >> 12), -52);
            amounts.push_back(std::ldexp(digits_of_one, int(random() % 142) - 90));
        }
        for (const int mode : modes) {
            if (std::fesetround(mode)) return 1;
            for (const double amount : amounts) sweep.search(amount, digits);
        }
        if (std::fesetround(FE_TONEAREST)) return 1;
    }
    std::cout << "Values checked: " << sweep.checked << ", mismatches: " << sweep.mismatches << '\n';
    return sweep.mismatches == 0 ? 0 : 1;
}
