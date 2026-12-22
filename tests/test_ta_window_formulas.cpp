#include "ta_na_recompute_cases.hpp"

using namespace pineforge;

int main() {
    const double gap = na<double>();
    const auto check = [](const char* name, double got, double want) {
        ta_na_cases::expect(name, "formula", "result", got, want);
    };
    ta::Linreg line(1);
    check("one-point fit", line.compute(4, 2), 4);
    check("one-point replacement", line.recompute(7, 2), 7);
    ta::Correlation corr(2);
    corr.compute(2, 5);
    check("constant abscissa", corr.compute(2, 9), 0);
    check("constant ordinate", corr.recompute(4, 5), 0);

    ta::RMA rma(2);
    rma.compute(2);
    rma.compute(4);
    rma.compute(gap);
    check("recursive mean", rma.compute(8), (8 + 3) / 2.0);
    ta::RSI rsi(2);
    rsi.compute(2);
    rsi.compute(4);
    rsi.compute(gap);
    // expectation corrected: 100 - 100/3 -> na, because only 2 to 4 is a change.
    check("one price change", rsi.compute(3), gap);
    ta::MFI money(2);
    money.compute(10, 1);
    money.compute(gap, 2);
    money.compute(8, 3);
    // expectation corrected: 0 -> 100*24/54, because 8*3 enters both sums after a gap.
    check("money direction", money.compute(6, 1), 100.0 * 24 / (24 + 24 + 6));
    ta::CMO momentum(2);
    momentum.compute(gap);
    momentum.compute(4);
    // expectation corrected: 100 -> na, because 4 to 6 is only the first change.
    check("momentum difference", momentum.compute(6), gap);

    ta::Rising rise(2);
    ta::Falling fall(2);
    rise.compute(0);
    fall.compute(0);
    check("one rise of two", rise.compute(1), 0);
    check("one fall of two", fall.compute(-1), 0);
    check("two rises", rise.compute(2), 1);
    check("two falls", fall.compute(-2), 1);
    check("empty rising span", ta::Rising(-1).compute(2), 1);
    check("empty falling span", ta::Falling(-1).compute(2), 1);

    // The right neighbour must confirm the turn. A provisional value
    // withdrawn on this bar must give the same answer as a missing one.
    ta::PivotHigh high(1, 1);
    ta::PivotLow low(1, 1);
    high.compute(1);
    low.compute(3);
    high.compute(3);
    low.compute(1);
    check("missing high confirmation", high.compute(gap), gap);
    check("missing low confirmation", low.compute(gap), gap);
    check("provisional high", high.recompute(2), 3);
    check("provisional low", low.recompute(2), 1);
    check("withdraw high confirmation", high.recompute(gap), gap);
    check("withdraw low confirmation", low.recompute(gap), gap);
    return ta_na_cases::failures != 0;
}
