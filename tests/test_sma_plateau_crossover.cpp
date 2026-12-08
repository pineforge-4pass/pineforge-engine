#include <pineforge/ta.hpp>

#include <cassert>
#include <cstdio>

/*
Not measured on TradingView: the bars are invented and every expected value is derived by hand here.
*/
int main() {
    constexpr double half_ulp = 0x1p-53;
    constexpr double flat = 0x1.0000000000001p-53;
    constexpr double source[] = {
        0x1p54, 0.0, 2.0, 2.0, flat, flat, flat, flat, flat, 3 * half_ulp,
    };
    constexpr int first_tie = 6;
    constexpr int rise = 9;
    pineforge::ta::SMA smooth_k(2);
    pineforge::ta::SMA smooth_d(2);
    pineforge::ta::Crossover crossover;

    for (int bar = 0; bar <= rise; ++bar) {
        // The first tie also replaces a provisional input that broke the flat run.
        const bool replace = bar == first_tie;
        if (replace) smooth_d.compute(smooth_k.compute(1.0));
        const double k = replace ? smooth_k.recompute(source[bar]) : smooth_k.compute(source[bar]);
        const double d = replace ? smooth_d.recompute(k) : smooth_d.compute(k);
        const bool crossed = crossover.compute(k, d);
        if (bar >= first_tie && bar < rise) {
            // Each two-sample window holds two copies of flat.
            std::fprintf(stderr, "bar %d: K=%a D=%a crossover=%d; want K=D=%a and crossover=0\n",
                         bar, k, d, crossed, flat);
            assert(k == flat && d == flat && !crossed);
        } else if (bar == rise) {
            // Round each two-sample sum before dividing, as on any varying window.
            constexpr double want_k = 2 * half_ulp;
            constexpr double want_d = 1.5 * half_ulp;
            std::fprintf(stderr, "bar %d: K=%a D=%a crossover=%d; want K=%a D=%a and crossover=1\n",
                         bar, k, d, crossed, want_k, want_d);
            assert(k == want_k && d == want_d && crossed);
        }
    }
}
