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

// All three grids divide a unit evenly and consist of whole thousandths.
// Read the whole units and the first three decimal places separately.
double whole_steps(double units, double step) {
    if (units < step) return 0;
    // Beyond the signed book count even a double's last bit is a whole step.
    if (units >= 0x1p63 * step) return units / step;
    char text[48];
    const auto end = std::to_chars(text, text + sizeof text, units, std::chars_format::fixed).ptr;
    std::uint64_t whole = 0;
    const auto point = std::from_chars(text, end, whole).ptr;
    unsigned thousandths = 0;
    if (point != end) {
        unsigned place = 100;
        for (auto digit = point + 1; digit != end && place; ++digit) {
            thousandths += (*digit - '0') * place;
            place /= 10;
        }
    }
    const auto per_unit = static_cast<unsigned>(std::round(1 / step));
    return static_cast<double>(whole * per_unit + thousandths / (1000 / per_unit));
}

double by_rounding(const Check& c) {
    const double unit_value = c.mark * c.point_value * c.fx * c.rate;
    if (!std::isfinite(unit_value) || !(unit_value > 0.0) || !std::isfinite(c.held)
        || !c.held || !std::isfinite(c.equity)) return 0.0;
    const double need = money(std::abs(c.held) * c.mark * c.point_value * c.fx * c.rate);
    // Derived from rule 21 (machine play); no TradingView reading
    const double shortfall = money(need - c.equity);
    if (!(shortfall > 0.0)) return 0.0;
    const double restore = shortfall / unit_value;
    if (!c.step || !std::isfinite(restore)) return c.multiple * restore;
    // One step costs unit_value * step. Divide by unit_value first (rule 21).
    // expectation corrected: binary floor -> decimal count, because rule 21 cuts to whole steps before multiplying.
    const double steps = whole_steps(restore, *c.step);
    const double count = steps > 0 ? c.multiple * steps : std::round(1.0 / *c.step);
    // Recorded on TradingView (2026-12-15): size is a whole number of 1e-8 units.
    // expectation corrected: round the total -> round each step, because each step is a whole number of 1e-8 units.
    const double units_per_step = std::round(*c.step * 1e8);
    return (count * units_per_step) * 1e-8;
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
