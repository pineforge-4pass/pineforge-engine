// Target: how many steps a margin call asks for. Rules 17 and 21 of docs/order-machine.md,
// worked out here on decimal text, give the count of the account's look.
#include <pineforge/order_money.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <utility>

namespace {
using namespace pineforge::order_machine;

struct Check {
    double share, mark, point_value, fx, equity, step;
    Steps held;

    // Rule 17: "For k whole steps, the size in units is `N × 1e-8`, N the whole number nearest to
    // `(k × step) / 1e-8`, a half going up". "From `2^51` such units up, that is from
    // 22517998.13685248, nothing is rounded any more, so a half stays."
    double units() const {
        const double count = static_cast<double>(std::abs(held)) * step / 1e-8;
        return (count < 0x1p51 ? std::round(count) : count) * 1e-8;
    }
    double required() const { return units() * mark * point_value * fx * share; }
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

// Rule 21: `missing = r(held units × (k × tick) × point value × conversion rate × margin
// fraction) − equity` and `short = r(missing × 100 / margin percent)`. "A margin declared as a
// fraction divides by the fraction, without the 100." "Floor first, then multiply. If the floor
// is zero, ask for one whole unit, not one step, and for all that is held where a step is larger
// than one unit. Count either at most as what is held at that look." "What is held at a look
// counts by the units that the money takes (rule 17), cut to whole steps by their decimal digits."
// No step here is larger than one unit.
Steps by_page(const Check& c) {
    const double missing = money(c.required()) - c.equity;
    if (!(missing > 0.0)) return 0;
    const double restore = money(missing / c.share) / (c.mark * c.point_value * c.fx);
    const double steps = whole_steps(restore, c.step);
    const double asked = steps > 0 ? 4 * steps : std::round(1 / c.step);
    const double held = std::min(static_cast<double>(std::abs(c.held)), whole_steps(c.units(), c.step));
    return static_cast<Steps>(std::min(asked, held));
}

// One lot, opened at the mark without a fee, in an account that has just this equity settled.
// The average is a quotient, so the lot can stand a last digit beside zero. The equity of the
// check becomes the one that the account tells, and the page's count goes by it.
Due by_account(Check& c) {
    Terms terms;
    terms.point_value = c.point_value;
    terms.long_margin = terms.short_margin = c.share;
    Account account({c.step}, terms);
    account.rate(c.fx);
    Account::State state;
    state.lots.push_back({1, c.held, c.mark, {}});
    (c.equity < 0 ? state.loss : state.gain) = std::abs(c.equity);
    account.restore(std::move(state));
    c.equity = account.equity(c.mark);
    return account.look(c.mark, 0);
}

struct Totals {
    int count = 0, called = 0, part = 0, differences = 0;

    void compare(Check c) {
        ++count;
        const auto actual = by_account(c);
        const auto expected = by_page(c);
        if (expected) ++called;
        if (expected && expected < std::abs(c.held)) ++part;
        if (expected == actual.steps && (expected > 0) == actual.sent) return;
        if (++differences <= 10)
            std::printf("held %lld mark %a value %a fx %a share %a equity %a step %a: "
                        "expected %lld steps, got %lld%s\n",
                        static_cast<long long>(c.held), c.mark, c.point_value, c.fx, c.share, c.equity,
                        c.step, static_cast<long long>(expected), static_cast<long long>(actual.steps),
                        actual.sent ? "" : " without a call");
    }

    void report(const char* group) {
        std::printf("%s: %d checks, %d with a call, %d of them for a part of the lot\n",
                    group, count, called, part);
        if (!part || called == count) {
            std::printf("%s NOT COMPARED: expected looks with a call, without one and for a part\n", group);
            ++differences;
        }
        count = called = part = 0;
    }
};
} // namespace

int main() {
    Totals totals;
    // At the low, equity is below the signed requirement of -20160.
    Check below{0.5, -40.32, 1000, 1, -24192, 1, 1};
    const auto low = by_account(below);
    if (!low.sent || low.steps != 1) {
        std::printf("below zero: expected a call for one unit, got %lld\n", static_cast<long long>(low.steps));
        ++totals.differences;
    }
    // The answer names the two sums that it has compared: 1 × -40.32 × 1000 × 0.5 is -20160.
    if (low.equity != -24192 || low.required != -20160) {
        std::printf("below zero: expected -24192 against -20160, got %g against %g\n", low.equity, low.required);
        ++totals.differences;
    }

    std::mt19937_64 source(60617);
    const auto fraction = [&] { return static_cast<double>(source() >> 11) * 0x1p-53; };
    const double steps[] = {1e-8, 1.0, 0.001, 0.25};
    const double shares[] = {1.0, 0.5, 0.1, 0.02, 1.0 / 3.0};

    // Equity at the requirement and at its rounded amount, above and below it by a share that
    // shrinks from a half to one part in 1e16, and about one whole unit of money above it,
    // from where on the account reads the requirement uncut.
    for (int i = 0; i < 100'000; ++i) {
        Check c{shares[i % 5], std::pow(10.0, 9.0 * fraction() - 4.0), i % 3 ? 1.0 : 50.0,
                i % 7 ? 1.0 : 1.0 + fraction(), 0.0, steps[i % 4], 0};
        const double units = std::pow(10.0, 8.0 * fraction() - 3.0);
        c.held = (i % 2 ? 1 : -1) * std::max<Steps>(1, static_cast<Steps>(units / c.step));
        const double required = c.required();
        const double share = 0.5 * std::pow(10.0, -16.0 * fraction());
        for (double equity : {required, std::nextafter(required, 0.0), money(required),
                              std::nextafter(money(required), 0.0), std::nextafter(required + 1.0, 0.0),
                              required + 1.0, required * (1.0 + share), required * (1.0 - share),
                              0.0, -required}) {
            c.equity = equity;
            totals.compare(c);
        }
    }
    totals.report("equity near the requirement");

    // Any size of price and any count that a book can hold.
    for (int i = 0; i < 100'000; ++i) {
        Check c{shares[i % 5], std::pow(10.0, 310.0 * fraction() - 155.0), 1.0, 1.0, 0.0, steps[i % 4],
                static_cast<Steps>(std::pow(2.0, 53.0 * fraction()))};
        const double required = c.required();
        for (double equity : {required * (1.0 + 4e-6 * (fraction() - 0.5)), required * 2.0, 0.0,
                              std::pow(10.0, 610.0 * fraction() - 305.0)}) {
            c.equity = equity;
            totals.compare(c);
        }
    }
    totals.report("any size");

    std::printf("%d differences\n", totals.differences);
    return totals.differences == 0 ? 0 : 1;
}
