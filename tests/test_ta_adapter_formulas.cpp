#include "ta_na_recompute_cases.hpp"

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/math.hpp>

#include <stdexcept>
#include <string>

using namespace pineforge;

int main() {
    const double gap = na<double>();
    const auto check = [](const char* name, double got, double want) {
        ta_na_cases::expect(name, "formula", "result", got, want);
    };
    source::PineDmiReference dmi(1, 1);
    dmi.compute(7, 5, 6);
    check("direction", dmi.compute(10, 8, gap).diplus, gap);
    source::PineSar sar(0.125, 0.125, 0.5);
    sar.compute(12, 8, 10);
    sar.compute(14, 11, 12);
    check("reversal", sar.compute(13, 7, gap), gap);

    source::SeriesMfi money;
    money.compute(10, 1, 1);
    money.compute(gap, 2, 1);
    money.compute(8, 3, 1);
    check("flow", money.compute(6, 1, 2), 0);
    source::SeriesCmo momentum;
    momentum.compute(gap, 1);
    momentum.compute(4, 1);
    check("movement", momentum.compute(6, 2), 100);
    source::SeriesRising rise;
    source::SeriesFalling fall;
    for (double x : {1, 2, 3}) {
        rise.compute(x, 1);
        fall.compute(-x, 1);
    }
    // expectation corrected: 0 -> 1, because an na keeps the two moves counted
    // before it. Recorded on TradingView.
    check("rising", rise.compute(gap, 2), 1);
    check("falling", fall.compute(gap, 2), 1);
    constexpr long long length = -2000000000000000LL;
    std::string message;
    try {
        source::SeriesHighest{}.compute(5, static_cast<double>(length));
    } catch (const std::runtime_error& error) {
        message = error.what();
    }
    check("negative period", message.find("(-1000000000000000)") != std::string::npos, 1);

    std::string oscillator_message;
    try {
        source::SeriesCmo{}.compute(5, static_cast<double>(length));
    } catch (const std::runtime_error& error) {
        oscillator_message = error.what();
    }
    check("oscillator length", oscillator_message.find("(-1000000000000000)") != std::string::npos, 1);

    source::SeriesMathSum variable;
    math::Sum fixed(2);
    for (double x : {2, 8}) {
        variable.compute(x, 1);
        fixed.compute(x);
    }
    check("rewindow on gap", variable.compute(gap, 2), fixed.compute(gap));
    variable.compute(6, 2);
    fixed.compute(6);
    check("withdraw latest term", variable.recompute(gap, 2), fixed.recompute(gap));
    return ta_na_cases::failures != 0;
}
