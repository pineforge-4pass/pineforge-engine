// The limit of 1e-10 on the two averages of ta.rsi. PineRsi, the class a
// script's call computes with, has it; the C++ class ta::RSI does not.
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/ta.hpp>

#include <cstdio>
#include <initializer_list>

namespace {

// The class inside PineFixedRsi, the type of a script's ta.rsi call. It is
// read off that type, so the rows hold for the class a script really gets.
template <class Checked>
struct Inside;
template <class Rsi>
struct Inside<pineforge::source::PineFixedLength<Rsi>> {
    using type = Rsi;
};
using ScriptRsi = Inside<pineforge::source::PineFixedRsi>::type;

}  // namespace

int main() {
    ScriptRsi after_rises(2);
    ScriptRsi after_falls(2);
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

    // The C++ class goes on with the quotient of the averages, as version
    // 1.16.0 (3c492b113) does. Thirty closes, 1 and 1 + 1/1024 in turn, make 29
    // changes and end with a rise. Counted in 1/1024, gain and loss are 1/2
    // each after two changes and add up to 1 from there on; after the 29th
    // they are 178956971/2^28 and 89478485/2^28. The 25 equal closes halve
    // both 25 times, to about 1.9e-11 and 9.7e-12, far below the limit. The
    // quotient stays, so the value is 100 * 178956971/2^28 = 66.66666679084301.
    pineforge::ta::RSI cpp(2);
    for (int i = 0; i < 30; ++i) cpp.compute(i % 2 == 0 ? 1.0 : 1.0009765625);
    double last = 0.0;
    for (int i = 0; i < 25; ++i) last = cpp.compute(1.0009765625);
    check("C++ class, alternating closes", 25, last, 100.0 * 178956971.0 / 268435456.0);
    return failures == 0 ? 0 : 1;
}
