#include <pineforge/order_action.hpp>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <random>

namespace {
namespace order = pineforge::order_action;

struct Check {
    double rate, multiple, held, mark, point_value, fx, equity;
    std::optional<double> step;
};

// Rule 17: round the shortest decimal half up, keeping all whole units.
double money(double value) {
    if (!std::isfinite(value) || value == 0.0) return value;
    // Fixed notation needs up to 324 fractional places for a binary64.
    char text[350];
    text[0] = '0'; // spare digit for a carry
    const auto end = std::to_chars(text + 1, text + sizeof text, std::abs(value),
                                   std::chars_format::fixed).ptr;
    bool fraction = false;
    int significant = 0;
    for (auto p = text + 1; p != end; ++p) {
        if (*p == '.') {
            fraction = true;
            continue;
        }
        if (significant == 0 && *p == '0') continue;
        if (++significant <= 10 || !fraction) continue;
        if (*p >= '5') {
            for (auto q = p - 1; ; --q) {
                if (*q == '.') continue;
                if (*q != '9') {
                    ++*q;
                    break;
                }
                *q = '0';
            }
        }
        double result = 0;
        std::from_chars(text, p, result);
        return std::copysign(result, value);
    }
    return value;
}

// Each step divides a unit evenly. The first eight decimal places count
// whole 1e-8 units in the fraction, without rounding the remaining digits.
double whole_steps(double units, double step) {
    if (units < step) return 0;
    // Beyond the signed book count even a double's last bit is a whole step.
    if (units >= 0x1p63 * step) return units / step;
    char text[48];
    const auto end = std::to_chars(text, text + sizeof text, units, std::chars_format::fixed).ptr;
    std::uint64_t whole = 0;
    const auto point = std::from_chars(text, end, whole).ptr;
    constexpr unsigned scale = 100'000'000;
    unsigned fraction = 0;
    if (point != end) {
        unsigned place = scale / 10;
        for (auto digit = point + 1; digit != end && place; ++digit) {
            fraction += (*digit - '0') * place;
            place /= 10;
        }
    }
    const auto per_unit = static_cast<unsigned>(std::round(1 / step));
    return static_cast<double>(whole * per_unit + fraction / (scale / per_unit));
}

double by_rounding(const Check& c) {
    const double unit_value = c.mark * c.point_value * c.fx * c.rate;
    if (!std::isfinite(unit_value) || !std::isfinite(c.held)
        || !c.held || !std::isfinite(c.equity)) return 0.0;
    const double need = money(std::abs(c.held) * c.mark * c.point_value * c.fx * c.rate);
    // Rule 21: round the requirement before subtracting equity.
    const double shortfall = money(need - c.equity);
    if (!(shortfall > 0.0)) return 0.0;
    // The requirement keeps the sign of the mark. The count is a distance in units.
    const double restore = std::abs(shortfall / unit_value);
    if (!std::isfinite(restore)) return restore;
    // Rule 21b: multiply the whole step count, or take one unit
    // when a positive shortage buys less than one step.
    const double step = c.step.value_or(1e-8);
    const double steps = whole_steps(restore, step);
    const double count = steps > 0 ? c.multiple * steps : std::round(1.0 / step);
    return order::step_units(count, step);
}

std::uint64_t bits(double value) {
    std::uint64_t result;
    static_assert(sizeof result == sizeof value);
    std::memcpy(&result, &value, sizeof result);
    return result;
}

struct Totals {
    int count = 0, called = 0, differences = 0;

    void compare(const Check& c) {
        ++count;
        const double expected = by_rounding(c);
        const double actual = order::MaintenanceTerms{c.rate, c.multiple}.slice(
            c.held, c.mark, c.point_value, c.fx, c.equity, c.step);
        if (expected > 0.0) ++called;
        if (bits(expected) == bits(actual)) return;
        if (++differences <= 10)
            std::printf("held %a mark %a value %a fx %a rate %a equity %a step %a: expected %a, got %a\n",
                        c.held, c.mark, c.point_value, c.fx, c.rate, c.equity, c.step.value_or(0.0),
                        expected, actual);
    }

    void report(const char* group) {
        std::printf("%s: %d checks, %d with a call\n", group, count, called);
        count = called = 0;
    }
};
} // namespace

int main() {
    Totals totals;
    // At the low, equity is below the signed requirement of -20160.
    const order::MaintenanceTerms half{0.5, 4};
    totals.differences += half.fits(-24192, 1, 1000, 1, -40.32, 1);
    totals.differences += half.requested(1, -40.32, 1000, 1, -24192, 1) != 1;

    std::mt19937_64 source(60617);
    const auto fraction = [&] { return static_cast<double>(source() >> 11) * 0x1p-53; };
    const std::optional<double> steps[] = {std::nullopt, 1.0, 0.001, 0.25};
    const double rates[] = {1.0, 0.5, 0.1, 0.02, 1.0 / 3.0};

    // Equity at the requirement, and above and below it by a share that
    // shrinks from a half to one part in 1e16, including the former
    // shortcut boundary.
    for (int i = 0; i < 2'000'000; ++i) {
        Check c{rates[i % 5], 4.0, 0.0, 0.0, i % 3 ? 1.0 : 50.0, i % 7 ? 1.0 : 1.0 + fraction(), 0.0,
                steps[i % 4]};
        c.held = (i % 2 ? 1.0 : -1.0) * std::pow(10.0, 8.0 * fraction() - 3.0);
        c.mark = std::pow(10.0, 9.0 * fraction() - 4.0);
        const double required = std::abs(c.held) * c.mark * c.point_value * c.fx * c.rate;
        const double share = 0.5 * std::pow(10.0, -16.0 * fraction());
        for (double equity : {required, std::nextafter(required, 0.0),
                              std::nextafter(required * 1.000001, 0.0), required * 1.000001,
                              std::nextafter(required * 1.000001, 2.0 * required),
                              required * (1.0 + share), required * (1.0 - share), 0.0, -required}) {
            c.equity = equity;
            totals.compare(c);
        }
    }
    totals.report("equity near the requirement");

    // Any size of amount, down to the smallest doubles and past the largest.
    for (int i = 0; i < 2'000'000; ++i) {
        Check c{rates[i % 5], 4.0, std::pow(10.0, 310.0 * fraction() - 155.0),
                std::pow(10.0, 310.0 * fraction() - 155.0), 1.0, 1.0, 0.0, steps[i % 4]};
        const double required = c.held * c.mark * c.rate;
        for (double equity : {required * (1.0 + 4e-6 * fraction()), required * 2.0, 0.0,
                              std::pow(10.0, 610.0 * fraction() - 305.0)}) {
            c.equity = equity;
            totals.compare(c);
        }
    }
    totals.report("any size");

    constexpr double infinity = std::numeric_limits<double>::infinity();
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    const double odd[] = {0.0, 1.0, -1.0, std::numeric_limits<double>::denorm_min(),
                          std::numeric_limits<double>::min(), std::numeric_limits<double>::max(),
                          infinity, -infinity, nan};
    for (double held : odd)
        for (double mark : odd)
            for (double equity : odd)
                for (const auto& step : steps)
                    totals.compare({1.0, 4.0, held, mark, 1.0, 1.0, equity, step});
    totals.report("special values");

    const order::MaintenanceTerms terms{1, 4};
    const double mark = std::numeric_limits<double>::max();
    const double raw = terms.requested(1, mark, 1, 1, 0, 1);
    const double capped = terms.slice(1, mark, 1, 1, 0, 1, order::BookSteps::single(1, 1));
    totals.differences += raw != 4;
    totals.differences += capped != 1;

    std::printf("%d differences\n", totals.differences);
    return totals.differences == 0 ? 0 : 1;
}
