// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

#include <cfenv>
#include <cstring>
#include <random>
#include <vector>

using namespace r4_test;

namespace {
// The same count and comparison with the library's round and nextafter.
namespace library {
double gap(double value) {
    return std::nextafter(value, std::numeric_limits<double>::infinity()) - value;
}

double steps(double size, double step) {
    const double held = std::abs(size), count = std::round(held / step), whole = count * step;
    const double miss = std::abs(held - whole), allowed = 4 * gap(std::max(held, whole));
    const bool fits = std::isfinite(held) && std::isfinite(step) && step > 0 && count >= 1
        && count <= 0x1p53 && std::isfinite(allowed) && miss <= allowed && miss < step / 2;
    return fits ? count : 0;
}

int compare(double left, double right) {
    const double unit = order_action::quantity_unit;
    // What is less than one unit is none (the comment at compare_quantity).
    for (double* size : {&left, &right})
        if (!steps(*size, unit) && std::abs(*size) < unit) *size = 0;
    const double a = steps(left, unit), b = steps(right, unit);
    const double apart = (a || !left) && (b || !right) ? a - b : (left - right) / unit;
    const double least = std::max(1.0, 4 * gap(std::max(std::abs(left), std::abs(right))) / unit);
    return left == right ? 0 : (apart >= least) - (apart <= -least);
}
} // namespace library

bool same(double a, double b) {
    return (std::isnan(a) && std::isnan(b)) || std::memcmp(&a, &b, sizeof a) == 0;
}

// Sizes from zero to the largest double, each next to its neighbours, and
// sizes a few last places beside a whole count of each step.
void as_the_library() {
    using Limits = std::numeric_limits<double>;
    const std::vector<double> steps{0.0, 1e-8, 0.001, 0.1, 0.25, 1.0, 3.0};
    std::vector<double> sizes{0.0, Limits::max(), Limits::infinity(), Limits::quiet_NaN()};
    const auto around = [&](double size, int places) {
        double below = size, above = size;
        sizes.push_back(size);
        for (int i = 0; i < places; ++i) {
            sizes.push_back(below = std::nextafter(below, 0.0));
            sizes.push_back(above = std::nextafter(above, Limits::infinity()));
        }
    };
    for (int e = -1074; e <= 1023; ++e) around(std::ldexp(1.0, e), 1);
    for (const double half : {0.5, 1.5, 2.5, 0x1p51 + 0.5, 0x1p52 - 0.5}) around(half, 1);
    for (const double step : steps)
        for (const double count : {1.0, 2.0, 3.0, 7.0, 99.0, 12345.0, 0x1p31, 0x1p52 + 1, 0x1p53, 1e17})
            around(count * (step ? step : order_action::quantity_unit), 5);
    std::mt19937_64 random(20261223);
    for (int i = 0; i < 5000; ++i) {
        double size;
        const std::uint64_t word = random() >> 1;
        std::memcpy(&size, &word, sizeof size);
        sizes.push_back(size);
    }
    int wrong = 0;
    for (const int mode : {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO}) {
        REQUIRE(std::fesetround(mode) == 0);
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            for (const double value : {sizes[i], -sizes[i]}) {
                wrong += !same(order_action::money_detail::nearest_whole(value), std::round(value));
                wrong += !same(order_action::money_detail::gap_above(value), library::gap(value));
            }
            for (const double step : steps) {
                const double count = library::steps(sizes[i], step);
                wrong += order_action::on_quantity_grid(sizes[i], step) != (count != 0);
                wrong += static_cast<double>(order_action::grid_count(sizes[i], step).value_or(0)) != count;
            }
            for (const std::size_t back : {0, 1, 4, 10}) {
                const double other = sizes[i < back ? i : i - back];
                wrong += order_action::compare_quantity(sizes[i], other) != library::compare(sizes[i], other);
            }
        }
    }
    CHECK(std::fesetround(FE_TONEAREST) == 0);
    CHECK(wrong == 0);
}

void at_cap(double step) {
    auto settings = spec("unit-comparison");
    settings.max_abs_units = 0.3;
    if (step) settings.quantity_grid = step;
    Host host;
    host.calculation = [step](Host& h) {
        switch (h.calculations) {
        case 1: put(h, tx(0.1, "first")); break;
        case 2: put(h, tx(0.2, "at cap")); break;
        case 3: put(h, tx(step ? step : order_action::quantity_unit, "over")); break;
        }
    };
    run(host, settings, {100, 100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].request().label == "at cap");
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::MaxAbsUnits);
    CHECK(refused.front().cursor.point.interval_index == 2);
}
} // namespace

int main() {
    test("book units without a declared step", [] { at_cap(0); });
    test("declared tenths", [] { at_cap(0.1); });
    test("proposal and remaining size", [] {
        using order_action::compare_quantity;
        // expectation corrected: 0.1 + 0.2 beside a step of 0.25, greater than 0.3 -> equal to it, because
        // every size is compared in units of 0.00000001, on any step (the comment at compare_quantity).
        CHECK(compare_quantity(0.1 + 0.2, 0.3) == 0);
        CHECK(compare_quantity(0.3, 0.1 + 0.2) == 0);
        CHECK(compare_quantity(0.3 + order_action::quantity_unit, 0.3) > 0);
        // Less than one unit apart is the same, exactly one unit is not, though the two doubles
        // of the last row are a little closer than that.
        CHECK(compare_quantity(1.0 / 3 + 1.0 / 3, 0.66666666) == 0);
        CHECK(compare_quantity(2, 2.00000001) < 0);
        // What is less than one unit is none, as in the book: one unit is more than that, and two
        // such sizes are the same.
        CHECK(compare_quantity(order_action::quantity_unit, 0.000000004) > 0);
        CHECK(compare_quantity(0.000000004, order_action::quantity_unit) < 0);
        CHECK(compare_quantity(0.000000009, 0) == 0);
    });
    test("counted in place as by the library", as_the_library);
    return failures ? 1 : 0;
}
