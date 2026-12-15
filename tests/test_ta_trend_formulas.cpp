#include "ta_na_recompute_cases.hpp"

using namespace pineforge;

int main() {
    const auto check = [](const char* name, double got, double want) {
        ta_na_cases::expect(name, "formula", "result", got, want);
    };
    const double gap = na<double>();

    ta::MACD macd(2, 3, 2);
    const auto first = macd.compute(4);
    check("first difference", first.macd_line, gap);
    const auto second = macd.compute(10);
    check("second signal", second.signal_line, gap);
    check("second histogram", second.histogram, gap);

    ta::ATR atr(2);
    atr.compute(7, 5, 6);
    check("true range", atr.compute(11, 9, gap), gap);
    check("replaced range", atr.recompute(13, 9, gap), gap);
    check("chart range", ta::ATR(1).compute(11, 9, gap, 15), gap);

    ta::StdDev sd(3);
    sd.compute(0.1);
    sd.compute(0.1);
    check("population spread", sd.compute(0.1), 0);

    ta::DMI dmi(1, 1);
    dmi.compute(7, 5, 6);
    check("positive direction", dmi.compute(10, 8, gap).diplus, gap);
    ta::DMI flat(1, 1);
    flat.compute(7, 5, 6);
    flat.compute(10, 8, 9);
    check("zero true range", flat.compute(9, 9, 9).diplus, gap);

    ta::SAR sar(0.125, 0.125, 0.5);
    sar.compute(12, 8, 10);
    sar.compute(14, 11, 12);
    check("reversal without close", sar.compute(13, 7, gap), gap);
    return ta_na_cases::failures != 0;
}
