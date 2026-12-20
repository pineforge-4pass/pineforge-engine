#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>

namespace {
using namespace pineforge;

struct Signals {
    bool over, under, cross;
};

struct Pair {
    ta::Crossover over;
    ta::Crossunder under;
    ta::Cross cross;

    Signals compute(double a, double b) {
        return {over.compute(a, b), under.compute(a, b), cross.compute(a, b)};
    }
    Signals recompute(double a, double b) {
        return {over.recompute(a, b), under.recompute(a, b), cross.recompute(a, b)};
    }
};

int failures = 0;

void expect(const char* row, Signals actual, Signals expected) {
    if (actual.over == expected.over && actual.under == expected.under &&
        actual.cross == expected.cross) return;
    std::fprintf(stderr, "FAIL %s: (over, under, cross) expected (%d,%d,%d), got (%d,%d,%d)\n",
                 row, expected.over, expected.under, expected.cross,
                 actual.over, actual.under, actual.cross);
    ++failures;
}

void adjacent_means() {
    ta::SMA three(3), two(2);
    Pair forward, reverse;
    // On bar 3, (0.05 + 0.1 + 0.1) / 3 < (0.1 + 0.1) / 2.
    const double prices[] = {0.05, 0.1, 0.1};
    for (double price : prices) {
        const double a = three.compute(price), b = two.compute(price);
        forward.compute(a, b);
        reverse.compute(b, a);
    }
    // On bar 4, 0.30000000000000004 / 3 is one double above 0.2 / 2.
    const double a = three.compute(0.1), b = two.compute(0.1);
    const double above = std::nextafter(0.1, 1.0);
    if (a != above || b != 0.1) {
        std::fprintf(stderr, "NOT COMPARED: expected means (%.17g,%.17g), got (%.17g,%.17g)\n",
                     above, 0.1, a, b);
        ++failures;
        return;
    }
    expect("one bit up", forward.compute(a, b), {true, false, true});
    expect("one bit down", reverse.compute(b, a), {false, true, true});
    // A replacement compares against bar 3 again, even after a temporary tie.
    expect("live tie", forward.recompute(b, b), {false, false, false});
    expect("live up", forward.recompute(a, b), {true, false, true});
    expect("live down", reverse.recompute(b, a), {false, true, true});
    // The next bar sees the one-bit lead as a lead, not a tie.
    expect("still above", forward.compute(2, 1), {false, false, false});
    expect("still below", reverse.compute(1, 2), {false, false, false});
}

void through_equality() {
    Pair above, below;
    above.compute(3, 2);
    below.compute(1, 2);
    // 2 - 2 = 0. Neither direction fires, and the last unequal side survives.
    expect("above to equal", above.compute(2, 2), {false, false, false});
    expect("below to equal", below.compute(2, 2), {false, false, false});
    // +1, 0, +1 and -1, 0, -1 leave equality without changing sides.
    expect("back above", above.compute(3, 2), {true, false, false});
    expect("back below", below.compute(1, 2), {false, true, false});
    // Replace the last bar: +1, 0, -1 and -1, 0, +1 change sides.
    expect("through to below", above.recompute(1, 2), {false, true, true});
    expect("through to above", below.recompute(3, 2), {true, false, true});
    expect("repeat below", above.recompute(1, 2), {false, true, true});
    expect("repeat above", below.recompute(3, 2), {true, false, true});
}
}  // namespace

int main() {
    adjacent_means();
    through_equality();
    return failures == 0 ? 0 : 1;
}
