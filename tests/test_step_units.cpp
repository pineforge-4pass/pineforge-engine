// SPDX-License-Identifier: Apache-2.0
// So many steps as units, against the same product on paper. A whole count below 2^53
// units of 1e-8 takes one product of doubles, and no whole number of 128 bits. Where the
// units read as decimals, they are the double next to that decimal. So are those of every
// larger count of the book, because "a size that is a whole number of the book's unit
// trades exactly as it was named" (docs/order-machine.md). A count that comes as a double
// is its units of 1e-8 times 1e-8 there.
//
// On Linux `long double` is wider than a double, on a Mac it isn't. So no answer leans on
// it. Where it held every digit, the old form in it gave the same counts.
#include <pineforge/order_action.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <type_traits>

namespace {
namespace order = pineforge::order_action;

constexpr std::uint64_t exact = std::uint64_t{1} << 53;

double read(const std::string& text) {
    double value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

// A double with a fraction has as many decimal places as binary ones.
int places(double count) {
    int result = 0;
    for (; std::isfinite(count) && count != std::floor(count); count *= 2) ++result;
    return result;
}

// The largest whole number on the way to so many steps in units of 10^unit.
double reach(double count, const order::SizeDecimal& step, int unit) {
    return std::ldexp(count, places(count)) * static_cast<double>(step.digits)
         * std::pow(10, std::max(0, step.power - unit));
}

// The reference: that product digit by digit, a half going up.
std::string on_paper(double count, const order::SizeDecimal& step, int unit) {
    const int after = places(count);
    char text[400];
    const int size = std::snprintf(text, sizeof text, "%.*f", after, count);
    std::string digits; // the last one first
    std::uint64_t carry = 0;
    const auto put = [&] {
        digits += static_cast<char>('0' + carry % 10);
        carry /= 10;
    };
    for (int i = size; i-- > 0;) {
        if (text[i] == '.') continue;
        carry += static_cast<std::uint64_t>(text[i] - '0') * step.digits;
        put();
    }
    while (carry) put();
    const int zeros = step.power - unit - after;
    if (zeros > 0) digits = std::string(static_cast<std::size_t>(zeros), '0') + digits;
    if (zeros < 0) {
        const auto cut = static_cast<std::size_t>(-zeros);
        digits.resize(std::max(digits.size(), cut) + 1, '0');
        const bool up = digits[cut - 1] >= '5';
        digits.erase(0, cut);
        auto digit = digits.begin();
        for (; up && *digit == '9'; ++digit) *digit = '0';
        if (up) ++*digit;
    }
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    return {digits.rbegin(), digits.rend()};
}

// The old form, one power of ten at a time. It is asked where the wide type held every digit.
bool as_before(double count, const order::SizeDecimal& step, int unit, const std::string& paper) {
    const double held = reach(count, step, unit) * std::pow(10, std::max(0, unit - step.power));
    if (std::numeric_limits<long double>::digits < 64 || !(held < 0x1p63)) return true;
    long double printed = static_cast<long double>(count) * step.digits;
    for (int p = step.power; p < unit; ++p) printed /= 10;
    for (int p = unit; p < step.power; ++p) printed *= 10;
    const auto old = std::to_string(static_cast<std::int64_t>(std::round(printed)));
    if (old == paper) return true;
    std::printf("%a steps of %llue%d: %s counts of 1e%d, before %s\n", count,
                static_cast<unsigned long long>(step.digits), step.power, paper.c_str(), unit, old.c_str());
    return false;
}

struct Case {
    order::SizeStep ten, plain;
    order::SizeDecimal scale;
    std::uint64_t most = 0; // the largest whole count below 2^53 units of 1e-8

    explicit Case(double value)
        : ten(value), plain(value, order::Arithmetic::Plain), scale(ten.decimal()) {
        if (scale.power < -8 || !scale.digits) return;
        most = (exact - 1) / scale.digits;
        for (int p = -8; p < scale.power; ++p) most /= 10;
    }

    // Without a text the count has more digits than 128 bits hold.
    template<class Count>
    bool same(Count steps, const order::SizeStep& step, const std::string& paper) const {
        const auto count = static_cast<double>(steps);
        const bool few = std::trunc(count) == count && std::abs(count) <= static_cast<double>(most);
        const bool named = std::is_integral_v<Count> && !few && scale.power >= -8 && scale.power <= 22;
        const bool as_decimal = step.arithmetic() == order::Arithmetic::Plain;
        const double smallest = paper.empty() ? std::numeric_limits<double>::infinity() : read(paper);
        if (named && !(smallest < 0x1p63)) return true; // no such count in a book
        double expected = 0;
        if (scale.digits && count) {
            if (paper.empty())
                expected = count * step;
            else if ((named || as_decimal) && smallest < 0x1p63)
                expected = smallest ? std::copysign(read(paper + "e-8"), count) : 0;
            else
                expected = std::copysign(as_decimal ? smallest / order::counts_in_unit
                                                    : smallest * order::quantity_unit, count);
        }
        order::TradeWork work;
        order::TradeWork::active = &work;
        const double units = order::step_units(steps, step);
        order::TradeWork::active = nullptr;
        const bool right_type = !scale.digits || work.wide_units == (few || named ? 0u : 1u);
        if (std::memcmp(&units, &expected, sizeof units) == 0 && right_type) return true;
        std::printf("%a steps of %.17g%s: %a units, expected %a, %llu in 128 bits\n", count,
                    static_cast<double>(step), named || as_decimal ? " as decimals" : "", units, expected,
                    static_cast<unsigned long long>(work.wide_units));
        return false;
    }

    // Long and short, and a whole count as a number of the book too.
    bool both(double count) const {
        const double way = reach(count, scale, -8);
        if (way >= 0x1p122 && way <= 0x1p127) return true; // here the 128 bits end
        const auto paper = way < 0x1p122 ? on_paper(count, scale, -8) : std::string();
        if (!paper.empty() && !as_before(count, scale, -8, paper)) return false;
        const bool counted = std::trunc(count) == count && count < 0x1p63;
        for (const auto* step : {&ten, &plain})
            for (const double steps : {count, -count})
                if (!same(steps, *step, paper)
                    || (counted && !same(static_cast<std::int64_t>(steps), *step, paper))) return false;
        return true;
    }
};

// So many steps in another unit. A margin call goes from the step of its run to the unit of
// the book that way, and a multiple with a fraction can leave one in its steps.
bool in_unit(double steps, const order::SizeDecimal& step, int unit) {
    const auto paper = on_paper(steps, step, unit);
    order::WholeProduct expected = 0;
    for (const char digit : paper) expected = expected * 10 + (digit - '0');
    if (order::steps_in(steps, step, {1, unit}) == expected) return as_before(steps, step, unit, paper);
    std::printf("%a steps of %llue%d are %s counts of 1e%d\n", steps,
                static_cast<unsigned long long>(step.digits), step.power, paper.c_str(), unit);
    return false;
}

} // namespace

int main() {
    std::mt19937_64 random(1);
    // Steps such as 0.001, 0.25, 3 and any other of up to seventeen digits.
    for (int power = -14; power <= 22; ++power) {
        for (const std::uint64_t digits : {std::uint64_t{1}, std::uint64_t{2}, std::uint64_t{3},
                                           std::uint64_t{5}, std::uint64_t{25}, std::uint64_t{125},
                                           std::uint64_t{1234567}, 1 + random() % 99999999999999999}) {
            const Case step(read(std::to_string(digits) + 'e' + std::to_string(power)));
            for (const auto count : {std::uint64_t{0}, std::uint64_t{1}, step.most, step.most + 1,
                                     exact - 1, exact, exact + 2})
                if (!step.both(static_cast<double>(count))) return 1;
            for (int i = 0; i < 200; ++i) {
                const auto count = static_cast<double>(random() >> (11 + random() % 53));
                // Whole, with a fraction, and too large for one.
                if (!step.both(count) || !step.both(count + 0.5) || !step.both(count * 1.1)
                    || !step.both(count * 0x1p40)) return 1;
            }
            for (const double odd : {std::numeric_limits<double>::infinity(),
                                     std::numeric_limits<double>::quiet_NaN(),
                                     std::numeric_limits<double>::max()})
                if (!step.both(odd)) return 1;
            constexpr double least = std::numeric_limits<double>::denorm_min();
            for (const double none : {least, -least})
                if (order::step_units(none, step.ten) != 0 || order::step_units(none, step.plain) != 0) return 1;
        }
    }
    // The caller diagnoses a step that is none.
    for (const double value : {0.0, -1.0, std::numeric_limits<double>::infinity()})
        for (const double count : {0.0, 1.0, 0x1p52, 0x1p80})
            if (!Case(value).both(count)) return 1;

    // Counts up to 2^63, whole ones and halves and quarters, in each unit of a book. On its own
    // grid a count stays, to the nearest whole one.
    for (const double declared : {1e-10, 1e-8, 0.0001, 0.001, 0.01, 0.25, 0.5, 1.0, 5.0, 100.0, 1000.0}) {
        const order::SizeDecimal step(declared);
        for (int i = 0; i < 300; ++i) {
            const double steps = static_cast<double>(random() >> (1 + random() % 63)) / (1 << i % 3);
            if (order::steps_in(steps, step, step) != static_cast<order::WholeProduct>(std::round(steps))) {
                std::printf("%a steps of %g don't stay\n", steps, declared);
                return 1;
            }
            for (int unit = -8; unit <= 0; ++unit)
                if (!in_unit(steps, step, unit)) return 1;
        }
    }
    // The first one has 54 bits before its zeros.
    const struct { double steps, step; int unit; std::int64_t count; } counts[] = {
        {25'000'000'001, 1, -8, 2'500'000'000'100'000'000}, {4.5, 0.001, -8, 450'000}, {0.5, 1, 0, 1},
        {-0.5, 1, 0, -1}, {0x1p62, 1, 0, std::int64_t{1} << 62}};
    for (const auto& row : counts)
        if (order::steps_in(row.steps, order::SizeDecimal(row.step), {1, row.unit}) != row.count) {
            std::printf("%a steps of %g aren't %lld counts of 1e%d\n", row.steps, row.step,
                        static_cast<long long>(row.count), row.unit);
            return 1;
        }
    // More than any book counts.
    for (const double steps : {0x1p123, std::numeric_limits<double>::infinity(),
                               std::numeric_limits<double>::quiet_NaN()})
        if (order::steps_in(steps, {1, 0}, {1, 0})) return 1;
    return 0;
}
