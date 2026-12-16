#include <pineforge/ta.hpp>

#include <cstdio>
#include <initializer_list>

int main() {
    pineforge::ta::RSI after_rises(2);
    pineforge::ta::RSI after_falls(2);
    for (double price : {3.0, 2.0, 1.0, 2.0}) after_rises.compute(price);
    for (double price : {1.0, 2.0, 3.0, 2.0}) after_falls.compute(price);

    int failures = 0;
    auto check = [&](const char* series, int flats, double actual, double expected) {
        if (actual != expected) {
            std::fprintf(stderr, "FAIL %s after %d flat bars: got %.17g, expected %.17g\n",
                         series, flats, actual, expected);
            ++failures;
        }
    };

    // The second rise leaves gain 3/4 and loss 1/4; the second fall reverses
    // them. Each flat bar halves both. After 31 flats both are above the
    // limit, after 32 only the smaller is below it, after 33 both are below.
    for (int flats = 0; flats <= 33; ++flats) {
        // Recorded on TradingView, 2026-12-13 (ta.rsi: loss average not above 1e-10 gives 100, then gain average not above 1e-10 gives 0).
        check("after rises", flats, after_rises.compute(3.0), flats < 32 ? 75.0 : 100.0);
        // Recorded on TradingView, 2026-12-13 (ta.rsi: loss average not above 1e-10 gives 100, then gain average not above 1e-10 gives 0).
        check("after falls", flats, after_falls.compute(1.0),
              flats < 32 ? 25.0 : (flats == 32 ? 0.0 : 100.0));
    }
    return failures == 0 ? 0 : 1;
}
