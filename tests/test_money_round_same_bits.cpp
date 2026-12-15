#include <pineforge/order_action.hpp>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <string>

namespace {
namespace order = pineforge::order_action;
constexpr double infinity = std::numeric_limits<double>::infinity();

// The rule written with a logarithm and a power, independent of the table.
double by_logarithm(double value) noexcept {
    if (!std::isfinite(value) || value == 0.0) return value;
    if (std::abs(value) >= 10000000000.0) return std::round(value);
    const double magnitude = std::floor(std::log10(std::abs(value)));
    const double exponent = 9.0 - magnitude;
    const double extra = std::max(0.0, exponent - std::numeric_limits<double>::max_exponent10);
    const double scale = std::pow(10.0, exponent - extra);
    const double rest = std::pow(10.0, extra);
    const double rounded = std::floor(std::abs(value) * scale * rest + 0.5) / rest / scale;
    return value < 0.0 ? -rounded : rounded;
}

std::uint64_t bits(double value) {
    std::uint64_t result;
    static_assert(sizeof result == sizeof value);
    std::memcpy(&result, &value, sizeof result);
    return result;
}

struct Checks {
    int count = 0;
    int differences = 0;

    void money(double value, double expected) {
        ++count;
        const double actual = order::money_round(value);
        if (bits(expected) == bits(actual) || (std::isnan(expected) && std::isnan(actual))) return;
        if (++differences <= 10)
            std::printf("money_round(%a): expected %a, got %a\n", value, expected, actual);
    }

    void both_signs(double value) {
        money(value, by_logarithm(value));
        money(-value, by_logarithm(-value));
    }

    void neighbours(double value, int distance) {
        both_signs(value);
        double below = value, above = value;
        for (int i = 0; i < distance; ++i) {
            below = std::nextafter(below, -infinity);
            above = std::nextafter(above, infinity);
            both_signs(below);
            both_signs(above);
        }
    }

    void report(const char* group) {
        std::printf("%s: %d comparisons\n", group, count);
        count = 0;
    }
};

bool check_money(Checks& checks) {
    // "x to ten significant digits, half up, but never coarser than one whole unit of money"
    using Limits = std::numeric_limits<double>;
    checks.money(1.99999999996e-300, 2e-300);
    checks.money(-1.99999999996e-300, -2e-300);
    checks.money(1e-300, 1e-300);
    checks.money(-1e-300, -1e-300);
    checks.money(1e-200, 1e9 / 1e209);
    checks.money(0.0, 0.0);
    checks.money(Limits::denorm_min(), Limits::denorm_min());
    checks.report("ten significant digits across the scale limit");

    for (double value : {0.0, infinity, Limits::quiet_NaN(), Limits::denorm_min(),
                         Limits::min(), Limits::max()})
        checks.both_signs(value);
    checks.report("special values");

    // Read the decimal directly, including subnormals. A power computed by
    // the math library need not be the nearest double to the decimal.
    double powers[26];
    for (int exponent = -323; exponent <= 308; ++exponent) {
        const std::string decimal = "1e" + std::to_string(exponent);
        const char* end = decimal.data() + decimal.size();
        double value = 0.0;
        const auto parsed = std::from_chars(decimal.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !(value > 0.0)) {
            std::printf("NOT COMPARED: could not read %s as a positive double, got %a\n",
                        decimal.c_str(), value);
            return false;
        }
        checks.neighbours(value, 64);
        if (exponent >= -13 && exponent <= 12) powers[exponent + 13] = value;
    }
    checks.report("powers of ten and neighbours");

    double scale = 1.0;
    for (int exponent = 9; exponent >= -13; --exponent) {
        for (int i = 0; i < 2000; ++i) {
            const double half = 1'000'000'000.5 + i * 4'499'999.0;
            checks.neighbours(half / scale, 1);
        }
        scale *= 10.0;
    }
    checks.report("half units and neighbours");

    std::mt19937_64 patterns(73427);
    for (int i = 0; i < 5'000'000; ++i) {
        const std::uint64_t pattern = patterns();
        double value;
        std::memcpy(&value, &pattern, sizeof value);
        checks.both_signs(value);
    }
    checks.report("random bits");

    std::mt19937_64 magnitudes(42853);
    for (int i = 0; i < 5'000'000; ++i) {
        const double fraction = static_cast<double>(magnitudes() >> 11) * 0x1p-53;
        checks.both_signs((1.0 + 9.0 * fraction) * powers[i % 26]);
    }
    checks.report("random decimal magnitudes");
    return true;
}
} // namespace

int main() {
    Checks checks;
    if (!check_money(checks)) return 1;
    std::printf("%d differences\n", checks.differences);
    return checks.differences == 0 ? 0 : 1;
}
