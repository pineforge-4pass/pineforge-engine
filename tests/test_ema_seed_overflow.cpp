#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    constexpr double m = std::numeric_limits<double>::max();
    pineforge::ta::EMA ema(3, pineforge::ta::EmaSeeding::SimpleAverage);
    const auto check = [](const char* name, double got, double expected) {
        if (got == expected || (std::isnan(got) && std::isnan(expected))) {
            std::printf("PASS %s\n", name);
            return true;
        }
        std::printf("FAIL %s: got %a, expected %a\n", name, got, expected);
        return false;
    };
    bool ok = check("first seed source", ema.compute(m), pineforge::na<double>());
    ok &= check("second seed source", ema.compute(m), pineforge::na<double>());
    // expectation corrected: M/3 -> na, because the second M overflowed the seed.
    ok &= check("EMA seed after overflow", ema.compute(-m), pineforge::na<double>());
    ok &= check("EMA after seed overflow", ema.compute(5), pineforge::na<double>());
    return ok ? 0 : 1;
}
