// SPDX-License-Identifier: Apache-2.0
// A close that names its lots counts them. Their units are whole counts already, so
// counting them spells no size as a decimal, and the answer is that of the decimal cut.
#include "../src/engine_settlement_stage.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

namespace {
using namespace pineforge;
using order_action::SizeDecimal;
using order_action::SizeStep;
using order_machine::Steps;
using Balance = detail::LotTotals::Balance;

// A thread keeps the decimals of the last two sizes it spelled. Were these two
// still there? Asked again until they are, a question puts them back.
bool kept() {
    bool both = true;
    const auto look = [&](double size, SizeDecimal decimal) {
        order_action::money_detail::sizes.get({size}, [&] {
            both = false;
            return decimal;
        });
    };
    look(0.125, {125, -3});
    look(0.25, {25, -2});
    return both;
}

// Lots of one step, of two, of three and so on.
bool work(int lots, const SizeStep& unit) {
    std::vector<double> sizes;
    for (int i = 1; i <= lots; ++i) sizes.push_back(order_machine::book_units(i, unit));
    Balance book;
    while (!kept()) {}
    for (const double size : sizes) book.add(size, unit);
    const bool counted = kept();
    if (book.count != Steps{lots} * (lots + 1) / 2 || book.extra != 0) {
        std::cerr << "NOT COMPARED: " << lots << " lots, steps " << book.count << " and beyond them "
                  << book.extra << '\n';
        return false;
    }
    // The cut of an order's size does spell it, so the question above can fail.
    while (!kept()) {}
    for (const double size : sizes) order_machine::whole_step_size(size, unit);
    if (kept()) {
        std::cerr << "NOT COMPARED: the cut of " << lots << " sizes spelled none\n";
        return false;
    }
    if (counted) return true;
    std::cerr << "FAIL: counting " << lots << " lots in steps of " << double(unit) << " spells their sizes\n";
    return false;
}

struct Answers {
    std::uint64_t compared = 0, booked = 0;
    bool good = true;

    void check(double size, const SizeStep& unit) {
        Balance book;
        const auto lot = book.try_add(size, unit);
        const auto cut = order_machine::whole_step_size(size, unit);
        const double rest = size - cut.units;
        ++compared;
        if (cut.steps.value_or(0) && cut.units == size) ++booked;
        const bool summed = !cut.steps
            || (book.count == *cut.steps && (book.extra == rest || std::isnan(rest)));
        if (summed && lot.steps == cut.steps && !std::memcmp(&lot.units, &cut.units, sizeof lot.units)) return;
        if (good) std::cerr << "FAIL: " << std::hexfloat << size << " in steps of " << double(unit)
                            << ": steps " << lot.steps.value_or(-1) << ", cut " << cut.steps.value_or(-1) << '\n';
        good = false;
    }
    void around(double size, const SizeStep& unit) {
        const double above = std::nextafter(size, std::numeric_limits<double>::infinity());
        const double below = std::nextafter(size, 0.0);
        check(size, unit);
        check(above, unit);
        check(below, unit);
        check(std::nextafter(above, std::numeric_limits<double>::infinity()), unit);
        check(std::nextafter(below, 0.0), unit);
    }
};

// Booked sizes, decimals as a host writes them, any other size, and their neighbours.
bool answers() {
    Answers all;
    std::mt19937_64 random(1);
    std::uniform_real_distribution<double> power(-8.5, 11.0);
    for (const double step : {1e-9, 1e-8, 1.5e-8, 1e-7, 1e-6, 1e-3, 0.01, 0.03, 0.1, 0.25, 1.0, 5.0, 100.0}) {
        const SizeStep unit(step);
        for (int i = 0; i < 5000; ++i) {
            const double size = std::pow(10.0, power(random));
            all.check(size, unit);
            if (size / step >= 0x1p53) continue;
            const double count = std::round(size / step);
            all.around(order_machine::book_units(count, unit), unit);
            all.around(count * step, unit);
            all.around(std::round(size * 1e4) / 1e4, unit);
        }
        // From here on a count can have more than fifteen digits.
        all.around(1e7, unit);
        for (const double size : {0.0, -0.0, -step, step, std::numeric_limits<double>::max(),
                                  std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
            all.check(size, unit);
    }
    if (all.booked < all.compared / 100) {
        std::cerr << "NOT COMPARED: only " << all.booked << " of " << all.compared << " sizes are whole counts\n";
        return false;
    }
    return all.good;
}
} // namespace

int main() {
    bool good = answers();
    for (const double step : {1e-8, 1e-3, 0.25})
        for (const int lots : {100, 400})
            if (!work(lots, SizeStep(step))) good = false;
    return good ? 0 : 1;
}
