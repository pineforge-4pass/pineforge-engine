#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <vector>

#include <pineforge/source/pine_ta_length.hpp>

namespace {

using pineforge::is_na;
using pineforge::na;
using pineforge::source::PineFixedHighest;
using pineforge::source::PineFixedHighestBars;
using pineforge::source::PineFixedLowest;
using pineforge::source::PineFixedLowestBars;
using pineforge::source::SeriesHighest;
using pineforge::ta::BarContextScope;

struct Row {
    int checks = 0;
    int first_bar = -1;
    double want = 0, got = 0;
    int want_count = 0, got_count = 0;

    void expect(int bar, double actual, double expected, double tolerance = 1e-9) {
        ++checks;
        if (first_bar >= 0 || (is_na(expected) ? is_na(actual)
                : std::fabs(actual - expected) <= tolerance)) return;
        first_bar = bar;
        want = expected;
        got = actual;
    }

    void count(int actual, int expected) {
        if (actual == expected || want_count != got_count) return;
        want_count = expected;
        got_count = actual;
    }
};

struct Results {
    int failures = 0;

    template<class F>
    void run(const char* name, F check) {
        Row r;
        try {
            check(r);
        } catch (const std::exception& e) {
            std::printf("FAIL %s: %s\n", name, e.what());
            ++failures;
            return;
        }
        if (!r.checks) r.count(0, 1);
        if (r.want_count != r.got_count) {
            std::printf("NOT COMPARED %s: reading count, expected %d, got %d\n",
                        name, r.want_count, r.got_count);
        } else if (r.first_bar >= 0) {
            std::printf("FAIL %s at bar %d: expected %.17g, got %.17g\n",
                        name, r.first_bar, r.want, r.got);
        } else {
            std::printf("PASS %s\n", name);
            return;
        }
        ++failures;
    }
};

// Highs on the two call schedules; other bars follow a periodic series.
double synthetic_high(int b) {
    switch (b) {
        case 3: return 120.0;
        case 10: return 110.0;
        case 17: return 135.0;
        case 24: return 150.0;
        case 31: return 170.0;
        case 38: return 140.0;
        case 45: return 160.0;
        case 52: return 130.0;
        case 59: return 155.0;
        case 66: return 210.0;
        case 73: return 190.0;
        case 80: return 180.0;
        case 87: return 195.0;
        case 12: return 115.0;
        case 21: return 145.0;
        case 30: return 165.0;
        case 39: return 125.0;
        case 48: return 150.0;
        case 57: return 175.0;
        case 75: return 200.0;
        case 84: return 185.0;
        default: return 100.0 + (b % 8) * 2.0;
    }
}

template<int N>
void cadence(Row& r, int period, const int (&sizes)[N]) {
    PineFixedHighest hi(5);
    PineFixedLowest mirror(5);
    int call = 0;
    for (int b = 0; b < 90; ++b) {
        BarContextScope scope(b, 0);
        if (b % period != 3) continue;
        const double h = hi.compute(synthetic_high(b));
        r.expect(b, mirror.compute(-synthetic_high(b)), is_na(h) ? h : -h, 0.0);
        const int size = is_na(h) ? 1 : static_cast<int>(std::llround(h * 100.0));
        if (call < N) r.expect(b, size, sizes[call]);
        if (period == 7 && call == 0) r.expect(b, h, na<double>());
        if (period == 7 && call == 1) r.expect(b, h, 120.0);
        if (call == 5) r.expect(b, h, period == 7 ? 170.0 : 165.0);
        ++call;
    }
    r.count(call, N);
}

void cadence_rows(Results& results) {
    // E4 tests/test_ta_extremes_ring.cpp:152
    results.run("cadence 7", [](Row& r) {
        const int sizes[] = {1, 12000, 13500, 15000, 17000, 17000,
                             17000, 17000, 17000, 21000, 21000, 21000, 21000};
        cadence(r, 7, sizes);
    });
    // E4 tests/test_ta_extremes_ring.cpp:170
    results.run("cadence 9", [](Row& r) {
        const int sizes[] = {1, 12000, 14500, 16500, 16500, 16500,
                             17500, 21000, 21000, 21000};
        cadence(r, 9, sizes);
    });
    // E4 tests/test_ta_extremes_ring.cpp:222
    results.run("sparse chart warmup", [](Row& r) {
        PineFixedHighest every(5);
        for (int b = 0; b < 4; ++b) {
            BarContextScope scope(b, 0);
            r.expect(b, every.compute(1.0 + b), na<double>());
        }
        { BarContextScope scope(4, 0); r.expect(4, every.compute(0.5), 4.0); }
        PineFixedHighest sparse(5);
        { BarContextScope scope(2, 0); r.expect(2, sparse.compute(7.0), na<double>()); }
        { BarContextScope scope(4, 0); r.expect(4, sparse.compute(3.0), 7.0); }
        { BarContextScope scope(5, 0); r.expect(5, sparse.compute(2.0), 7.0); }
        PineFixedHighest fourth(5);
        { BarContextScope scope(2, 0); fourth.compute(7.0); }
        { BarContextScope scope(4, 0); fourth.compute(3.0); }
        { BarContextScope scope(5, 0); fourth.compute(2.0); }
        { BarContextScope scope(8, 0); r.expect(8, fourth.compute(1.0), 7.0); }
        PineFixedHighest later(3);
        { BarContextScope scope(7, 7); r.expect(7, later.compute(1.0), na<double>()); }
        { BarContextScope scope(8, 7); r.expect(8, later.compute(2.0), na<double>()); }
        { BarContextScope scope(9, 7); r.expect(9, later.compute(0.5), 2.0); }
    });
    // E4 tests/test_ta_extremes_ring.cpp:250
    results.run("cadence 7 offsets", [](Row& r) {
        const double expected[] = {0, -7, 0, 0, 0, -7, -14, -21, -28, 0};
        PineFixedHighestBars high(5);
        PineFixedLowestBars low(5);
        int call = 0;
        for (int b = 0; b < 70; ++b) {
            BarContextScope scope(b, 0);
            if (b % 7 != 3) continue;
            const double h = high.compute(synthetic_high(b));
            const double l = low.compute(-synthetic_high(b));
            if (call < 10) {
                r.expect(b, h, call == 0 ? na<double>() : expected[call]);
                r.expect(b, l, call == 0 ? na<double>() : expected[call]);
            }
            ++call;
        }
        r.count(call, 10);
    });
    const double xs[] = {5.0, 9.0, 9.0, 1.0};
    const double ys[] = {5.0, 1.0, 1.0, 9.0};
    // E4 tests/test_ta_extremes_ring.cpp:283
    results.run("newest tied high in chart", [&](Row& r) {
        PineFixedHighestBars high(4);
        double v = na<double>();
        for (int b = 0; b < 4; ++b) { BarContextScope scope(b, 0); v = high.compute(xs[b]); }
        r.expect(3, v, -1.0);
    });
    // E4 tests/test_ta_extremes_ring.cpp:284
    results.run("newest tied low in chart", [&](Row& r) {
        PineFixedLowestBars low(4);
        double v = na<double>();
        for (int b = 0; b < 4; ++b) { BarContextScope scope(b, 0); v = low.compute(ys[b]); }
        r.expect(3, v, -1.0);
    });
    // E4 tests/test_ta_extremes_ring.cpp:287
    results.run("newest tied high without chart", [&](Row& r) {
        PineFixedHighestBars high(4);
        double v = na<double>();
        for (double x : xs) v = high.compute(x);
        r.expect(3, v, -1.0);
    });
    // E4 tests/test_ta_extremes_ring.cpp:301
    results.run("three present calls across na", [](Row& r) {
        PineFixedHighestBars high(3);
        const double values[] = {9.0, na<double>(), 7.0, 2.0};
        for (int b = 0; b < 4; ++b) {
            BarContextScope scope(b, 0);
            const double v = high.compute(values[b]);
            if (b == 1) r.expect(b, v, na<double>());
            if (b == 3) r.expect(b, v, -3.0);
        }
    });
}

// The reference retains every chart bar, including a missing source.
template<bool Maximum, bool Offset>
struct EveryBarReference {
    int length;
    std::deque<double> bars;

    explicit EveryBarReference(int n) : length(n) {}
    double answer() const {
        if (static_cast<int>(bars.size()) < length) return na<double>();
        double best = na<double>(), offset = na<double>();
        int used = 0;
        for (auto it = bars.rbegin(); it != bars.rend() && used < length; ++it) {
            if (is_na(*it)) continue;
            ++used;
            if (is_na(best) || (Maximum ? *it > best : *it < best) || (!Offset && *it == best)) {
                best = *it;
                offset = -static_cast<double>(it - bars.rbegin());
            }
        }
        return Offset ? offset : best;
    }
    double compute(double x) { bars.push_back(x); return answer(); }
    double recompute(double x) {
        if (bars.empty()) return compute(x);
        bars.back() = x;
        return answer();
    }
};

std::vector<double> make_series(int n, std::uint32_t x, int na_every) {
    std::vector<double> out;
    for (int i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        double v = 100.0 + static_cast<double>((x >> 8) % 100000) / 1000.0;
        if (na_every > 0 && (i % na_every) == na_every - 1) v = na<double>();
        out.push_back(v);
    }
    return out;
}

template<class Site, bool Maximum, bool Offset>
void every_bar(Row& r, int na_every, std::uint32_t base_seed) {
    for (int length : {1, 2, 3, 5, 8, 13, 50}) {
        const auto seed = base_seed + length;
        const auto xs = make_series(257, seed, na_every);
        const auto ys = make_series(257, seed ^ 0x9e3779b9u, na_every);
        for (int mode = 0; mode < 3; ++mode) {
            Site site(length);
            EveryBarReference<Maximum, Offset> ref(length);
            for (int b = 0; b < 257; ++b) {
                const int origin = mode == 2 ? 1000 : 0;
                const auto ticks = [&] {
                    r.expect(origin + b, site.compute(xs[b]), ref.compute(xs[b]), 0.0);
                    if (b % 3 == 2)
                        r.expect(origin + b, site.recompute(ys[b]), ref.recompute(ys[b]), 0.0);
                };
                if (mode == 0) ticks();
                else { BarContextScope scope(origin + b, origin); ticks(); }
            }
        }
    }
}

void every_bar_rows(Results& results) {
    // E4 tests/test_ta_extremes_ring.cpp:338
    results.run("every bar high with na", [](Row& r) { every_bar<PineFixedHighest, true, false>(r, 7, 17u); });
    // E4 tests/test_ta_extremes_ring.cpp:339
    results.run("every bar low with na", [](Row& r) { every_bar<PineFixedLowest, false, false>(r, 7, 29u); });
    // E4 tests/test_ta_extremes_ring.cpp:340
    results.run("every bar high", [](Row& r) { every_bar<PineFixedHighest, true, false>(r, 0, 3u); });
    // E4 tests/test_ta_extremes_ring.cpp:341
    results.run("every bar low", [](Row& r) { every_bar<PineFixedLowest, false, false>(r, 0, 5u); });
    // E4 tests/test_ta_extremes_ring.cpp:342
    results.run("every bar high offset", [](Row& r) { every_bar<PineFixedHighestBars, true, true>(r, 0, 7u); });
    // E4 tests/test_ta_extremes_ring.cpp:343
    results.run("every bar low offset", [](Row& r) { every_bar<PineFixedLowestBars, false, true>(r, 0, 11u); });
    // E4 tests/test_ta_extremes_ring.cpp:351
    results.run("first recompute", [](Row& r) {
        PineFixedHighest high(3);
        EveryBarReference<true, false> ref(3);
        r.expect(0, high.recompute(2.0), ref.recompute(2.0), 0.0);
        r.expect(1, high.compute(5.0), ref.compute(5.0), 0.0);
        r.expect(2, high.compute(1.0), ref.compute(1.0), 0.0);
        PineFixedHighestBars offset(2);
        r.expect(0, offset.recompute(1.0), na<double>());
        BarContextScope scope(0, 0);
        PineFixedLowest low(2);
        r.expect(0, low.recompute(4.0), na<double>());
    });
    // E4 tests/test_ta_extremes_ring.cpp:406
    results.run("nested chart calls", [](Row& r) {
        // Each four-bar bucket has its own bar index inside the chart context.
        const auto chart = make_series(200, 99u, 0);
        PineFixedHighest chart_hi(5), htf_hi(3), htf_cond(3);
        EveryBarReference<true, false> chart_ref(5), htf_ref(3);
        int sub = 0, eval_complete = 0;
        double bucket_high = na<double>();
        for (int b = 0; b < 200; ++b) {
            BarContextScope chart_scope(b, 0);
            bucket_high = is_na(bucket_high) ? chart[b] : std::fmax(bucket_high, chart[b]);
            const bool complete = ++sub == 4;
            if (complete) ++eval_complete;
            const int sec_bar = complete ? eval_complete - 1 : eval_complete;
            {
                BarContextScope sec_scope(sec_bar, 0);
                if (sub == 1) {
                    htf_hi.compute(bucket_high);
                    htf_ref.compute(bucket_high);
                } else {
                    r.expect(b, htf_hi.recompute(bucket_high), htf_ref.recompute(bucket_high), 0.0);
                }
                if (complete && sec_bar % 2 == 0) {
                    const double v = htf_cond.recompute(bucket_high);
                    if (sec_bar >= 2) r.expect(b, is_na(v), false);
                    if (sec_bar == 0) r.expect(b, v, na<double>());
                }
            }
            if (complete) { sub = 0; bucket_high = na<double>(); }
            r.expect(b, chart_hi.compute(chart[b]), chart_ref.compute(chart[b]), 0.0);
        }
    });
}

// expectation corrected: the lows of the old run -> those below, because the
// prices are made up.
void restart(Row& r, double start_low, double expected) {
    PineFixedLowest low(10);
    for (int b = 0; b <= 87; ++b) {
        BarContextScope scope(b, 0);
        const bool in_run = b >= 20 && b <= 36;
        if (!in_run && b != 87) continue;
        const double x = b == 26 ? 100.0 : in_run ? 110.0 + (b % 3) * 0.5 : start_low;
        const double v = low.compute(x);
        if (b == 35) r.expect(b, v, 100.0);
        if (b == 36) r.expect(b, v, 110.0);
        if (b == 87) r.expect(b, v, expected);
    }
}

void sparse_rows(Results& results) {
    // E4 tests/test_ta_extremes_ring.cpp:445
    results.run("minimum after period wrap", [](Row& r) {
        PineFixedLowest low(10);
        const auto low_at = [](int b) {
            if (b == 3) return 90.0;
            if (b < 4) return 95.0;
            if (b == 42) return 110.0;
            if (b >= 37 && b <= 46) return 120.0;
            return 130.0;
        };
        for (int b = 0; b <= 52; ++b) {
            BarContextScope scope(b, 0);
            const int m = b % 49;
            if (!(m < 4 || (m >= 37 && m < 47) || m == 48 || (b >= 49 && b <= 52))) continue;
            const double v = low.compute(low_at(b));
            if (b < 9) r.expect(b, v, na<double>());
            if (b == 46 || (b >= 48 && b <= 52)) r.expect(b, v, 110.0);
        }
    });
    // E4 tests/test_ta_extremes_ring.cpp:470
    results.run("restart below minimum", [](Row& r) { restart(r, 108.0, 108.0); });
    // E4 tests/test_ta_extremes_ring.cpp:472
    results.run("restart above minimum", [](Row& r) { restart(r, 112.0, 110.0); });
    // E4 tests/test_ta_extremes_ring.cpp:496
    results.run("sparse extrema from actual calls", [](Row& r) {
        PineFixedLowest low(10);
        PineFixedHighest high(10), negative_high(10);
        int call = 0;
        for (int b = 0; b <= 200; ++b) {
            BarContextScope scope(b, 0);
            if (b % 13 != 5) continue;
            ++call;
            const double price = 100000.0 + b;
            const double oldest = 100005.0 + 13.0 * (call > 10 ? call - 10 : 0);
            r.expect(b, low.compute(price), call == 1 ? na<double>() : oldest);
            r.expect(b, high.compute(price), call == 1 ? na<double>() : price);
            r.expect(b, negative_high.compute(-price), call == 1 ? na<double>() : -oldest);
        }
        r.count(call, 16);
    });
}

double synthetic_low(int b) {
    const double within[] = {0.0, 6.0, 0.0, 9.0};
    return 200.0 + (b / 4) * 10.0 + within[b % 4];
}

// Walked by hand from the C4a rule (last `length` present values) on the
// tape below, after chart warmup: bar 4 holds {206,200,209} (low 200, high 209).
void periodic_na(Row& r, bool chart) {
    const int lows[] = {
        7, 7, 20001, 20001, 20901, 21001, 21901, 22001, 22901, 23001,
        23901, 24001, 24901, 25001, 25901, 26001, 26901, 27001, 27901, 28001};
    const int highs[] = {
        7, 7, 21601, 21901, 22601, 22901, 23601, 23901, 24601, 24901,
        25601, 25901, 26601, 26901, 27601, 27901, 28601, 28901, 29601, 29901};
    const int gap_lows[] = {
        7, 20001, 20001, 21001, 22001, 23001,
        24001, 25001, 26001, 27001, 28001};
    const int gap_highs[] = {
        7, 20901, 21901, 22901, 23901, 24901,
        25901, 26901, 27901, 28901, 29901};
    const auto qty = [](int q) { return q == 7 ? na<double>() : (q - 1) / 100.0; };
    PineFixedLowest low(5);
    PineFixedHighest high(5);
    int entry = 0;
    for (int b = 0; b < 42; ++b) {
        const double x = b % 4 == 0 ? na<double>() : synthetic_low(b);
        double v, h;
        if (chart) {
            BarContextScope scope(b, 0);
            v = low.compute(x);
            h = high.compute(x);
        } else {
            v = low.compute(x);
            h = high.compute(x);
        }
        if (b == 0) { r.expect(b, v, na<double>()); r.expect(b, h, na<double>()); }
        if (b >= 4 && b % 4 == 0) {
            r.expect(b, v, qty(gap_lows[b / 4]), 0.0051);
            r.expect(b, h, qty(gap_highs[b / 4]), 0.0051);
        }
        if (b % 2 == 1 && b <= 39) {
            if (entry < 20) {
                r.expect(b, v, qty(lows[entry]), 0.0051);
                r.expect(b, h, qty(highs[entry]), 0.0051);
            }
            ++entry;
        }
        if (b >= 4 && b % 4 == 1 && b <= 39) {   // bar 41 has no signal row
            r.expect(b, v, qty(lows[(b - 1) / 2]), 0.0051);
            r.expect(b, h, qty(highs[(b - 1) / 2]), 0.0051);
        }
        if (b == 9) { r.expect(b, v, 209.0); r.expect(b, h, 226.0); }    // {209,216,210,219,226}
        if (b == 11) { r.expect(b, v, 210.0); r.expect(b, h, 229.0); }   // {210,219,226,220,229}
    }
    r.count(entry, 20);
}

int call_bar(int i) { return 5 + 13 * i; }

double leading_source(int s, int i) {
    const int leading[] = {1, 2, 5, 2, 4};
    const double mixed[2][13] = {
        {NAN, NAN, -24, -14, -2, -6, 12, -4, -8, 4, -32, -20, -48},
        {NAN, NAN, NAN, NAN, -16, -6, 8, -4, -10, 2, -36, -40, -72},
    };
    if (i < leading[s]) return na<double>();
    if (s == 0 && i == 7) return 510.0;
    return s < 3 ? 400.0 + 100.0 * s + 20.0 * i : mixed[s - 3][i];
}

void leading_na(Row& r, int s, const double (&expected)[13], double tolerance) {
    PineFixedLowest low(10);
    PineFixedLowestBars offset(10);
    for (int i = 0; i < 13; ++i) {
        const int b = call_bar(i);
        BarContextScope scope(b, 0);
        const double x = leading_source(s, i);
        const double k = offset.compute(x);
        r.expect(b, low.compute(x), expected[i], tolerance);
        r.expect(b, is_na(k), is_na(expected[i]));
        if (s == 0) {
            if (i == 1) r.expect(b, k, 0.0);
            if (i == 2) r.expect(b, k, -13.0);
            if (i == 6) r.expect(b, k, -65.0);
            if (i == 8) r.expect(b, k, -91.0);
            if (i == 12) r.expect(b, k, -117.0);
        }
    }
}

void missing_rows(Results& results) {
    // Rows walked by hand from the C3a / C4a rules (last `length` present values): leading na executions do not
    // take slots, while chart warmup still follows the call site's bar.
    // E4 tests/test_ta_extremes_ring.cpp:534
    results.run("periodic na without chart", [](Row& r) { periodic_na(r, false); });
    // E4 tests/test_ta_extremes_ring.cpp:538
    results.run("periodic na in chart", [](Row& r) { periodic_na(r, true); });
    // E4 tests/test_ta_extremes_ring.cpp:574
    results.run("cadence 13 positive", [](Row& r) {
        const double expected[] = {NAN, 200, 200, 200, 200, 200, 200, 200, 200, 200, 220, 240, 260};
        PineFixedLowest low(10);
        for (int i = 0; i < 13; ++i) {
            const int b = call_bar(i);
            BarContextScope scope(b, 0);
            const double v = low.compute(200.0 + 20.0 * i);
            r.expect(b, v, expected[i], 0.051);
            if (i >= 1 && i <= 9) r.expect(b, v, 200.0);
        }
    });
    // E4 tests/test_ta_extremes_ring.cpp:579
    results.run("cadence 13 mixed", [](Row& r) {
        const double source[] = {6, -8, -12, -20, -4, 10, 14, -6, -16, -2, -10, -18, -24};
        const double expected[] = {NAN, -8, -12, -20, -20, -20, -20, -20, -20, -20, -20, -20, -24};
        PineFixedLowest low(10);
        for (int i = 0; i < 13; ++i) {
            const int b = call_bar(i);
            BarContextScope scope(b, 0);
            const double v = low.compute(source[i]);
            r.expect(b, v, expected[i], 0.006);
            if (i >= 1) r.expect(b, v < 0.0, true);
        }
    });
    // Row walked by hand from the C3a / C4a rules (last `length` present values); leading na calls take no
    // slots and the first present value answers after chart warmup.
    // E4 tests/test_ta_extremes_ring.cpp:612
    results.run("one leading na", [](Row& r) {
        leading_na(r, 0, {NAN, 420, 420, 420, 420, 420, 420, 420, 420, 420, 420, 440, 460}, 0.051);
    });
    // E4 tests/test_ta_extremes_ring.cpp:614
    results.run("two leading na, rising", [](Row& r) {
        leading_na(r, 1, {NAN, NAN, 540, 540, 540, 540, 540, 540, 540, 540, 540, 540, 560}, 0.051);
    });
    // E4 tests/test_ta_extremes_ring.cpp:616
    results.run("five leading na", [](Row& r) {
        leading_na(r, 2, {NAN, NAN, NAN, NAN, NAN, 700, 700, 700, 700, 700, 700, 700, 700}, 0.051);
    });
    // E4 tests/test_ta_extremes_ring.cpp:618
    results.run("two leading na, mixed", [](Row& r) {
        leading_na(r, 3, {NAN, NAN, -24, -24, -24, -24, -24, -24, -24, -24, -32, -32, -48}, 0.0051);
    });
    // E4 tests/test_ta_extremes_ring.cpp:620
    results.run("four leading na, mixed", [](Row& r) {
        leading_na(r, 4, {NAN, NAN, NAN, NAN, -16, -16, -16, -16, -16, -16, -36, -40, -72}, 0.0051);
    });
    // E4 tests/test_ta_extremes_ring.cpp:656
    results.run("first three calls", [](Row& r) {
        PineFixedLowest low(10);
        { BarContextScope scope(5, 0);  r.expect(5, low.compute(na<double>()), na<double>()); }
        { BarContextScope scope(18, 0); r.expect(18, low.compute(420.0), 420.0); }
        { BarContextScope scope(31, 0); r.expect(31, low.compute(440.0), 420.0); }
    });
}

void sparse_na(Row& r, bool falling) {
    PineFixedLowest low(10);
    int checked = 0;
    for (int b = 0; b <= 200; ++b) {
        BarContextScope scope(b, 0);
        const bool valid_call = b % 13 == 5;
        const bool na_call = b >= 100 && b % 13 == 6;
        if (!valid_call && !na_call) continue;
        const int last = na_call ? b - 1 : b;
        const int oldest = std::max(5, last - 9 * 13);
        const double expected = falling ? 3000.0 - last : 3000.0 + oldest;
        if (na_call) {
            r.expect(b, low.compute(na<double>()), expected);
            continue;
        }
        const double v = low.compute(falling ? 3000.0 - b : 3000.0 + b);
        if (b >= 122) { r.expect(b, v, expected); ++checked; }
    }
    r.count(checked, 7);
}

void walk_back_rows(Results& results) {
    // E4 tests/test_ta_extremes_ring.cpp:691
    results.run("two independent sparse sites", [](Row& r) {
        struct Call { int bar; bool low; double x, expected; };
        const Call calls[] = {
            {18, false, NAN, NAN}, {25, true, NAN, NAN}, {28, false, NAN, NAN},
            {35, true, NAN, NAN}, {41, false, NAN, NAN}, {45, true, NAN, NAN},
            {50, false, NAN, NAN}, {52, true, NAN, NAN}, {57, false, NAN, NAN},
            {67, true, NAN, NAN}, {70, false, NAN, NAN}, {74, true, NAN, NAN},
            {80, true, NAN, NAN}, {84, false, NAN, NAN}, {89, true, NAN, NAN},
            {96, false, NAN, NAN},
            {104, true, 6, 6}, {147, false, 8, 8}, {153, true, 4, 4},
            // E4 tests/test_ta_extremes_ring.cpp:672
            {165, false, 5, 8}, {168, true, 3, 3},
            // E4 tests/test_ta_extremes_ring.cpp:674
            {177, false, 2, 8}, {195, false, 20, 20},
            // E4 tests/test_ta_extremes_ring.cpp:676
            {198, true, 16, 3},
            // E4 tests/test_ta_extremes_ring.cpp:678
            {218, false, 6, 20},
            // E4 tests/test_ta_extremes_ring.cpp:680
            {220, true, 10, 3},
            // E4 tests/test_ta_extremes_ring.cpp:682
            {227, false, 7, 20},
            // E4 tests/test_ta_extremes_ring.cpp:684
            {231, true, 5, 3},
            // E4 tests/test_ta_extremes_ring.cpp:686
            {240, false, 2, 20}, {241, true, 1, 1}, {255, true, -8, -8},
            // E4 tests/test_ta_extremes_ring.cpp:688
            {273, false, -4, 20},
        };
        PineFixedLowest low(11);
        PineFixedHighest high(11);
        int readings = 0;
        for (const auto& c : calls) {
            BarContextScope scope(c.bar, 0);
            const double v = c.low ? low.compute(c.x) : high.compute(c.x);
            r.expect(c.bar, v, c.expected, 0.0007);
            if (c.bar == 240) r.expect(c.bar, v, 20.0, 1e-6);
            if (c.bar == 273) r.expect(c.bar, v, 20.0);
            ++readings;
        }
        r.count(readings, 32);
    });
    const double xs[] = {9.0, 8.0, na<double>(), 7.0, 2.0, 1.0};
    // E4 tests/test_ta_extremes_ring.cpp:725
    results.run("five present calls across na", [&](Row& r) {
        PineFixedHighestBars high(5);
        PineFixedLowestBars low(5);
        for (int b = 0; b < 6; ++b) {
            BarContextScope scope(b, 0);
            const double h = high.compute(xs[b]), l = low.compute(xs[b]);
            if (b == 2) { r.expect(b, h, na<double>()); r.expect(b, l, na<double>()); }
            if (b == 5) { r.expect(b, h, -5.0); r.expect(b, l, 0.0); }
        }
    });
    // E4 tests/test_ta_extremes_ring.cpp:739
    results.run("range across na", [&](Row& r) {
        PineFixedHighest high(5);
        PineFixedLowest low(5);
        for (int b = 0; b < 6; ++b) {
            BarContextScope scope(b, 0);
            const double v = high.compute(xs[b]) - low.compute(xs[b]);
            if (b == 2) r.expect(b, v, na<double>());
            if (b == 5) r.expect(b, v, 8.0);
        }
    });
    // E4 tests/test_ta_extremes_ring.cpp:768
    results.run("rising with sparse na", [](Row& r) { sparse_na(r, false); });
    // E4 tests/test_ta_extremes_ring.cpp:773
    results.run("falling with sparse na", [](Row& r) { sparse_na(r, true); });
}

template<class Site, int N>
void consecutive(Row& r, int length, const double (&xs)[N], const double (&expected)[N]) {
    Site site(length);
    for (int b = 0; b < N; ++b) r.expect(b, site.compute(xs[b]), expected[b]);
}

void edge_rows(Results& results) {
    const double missing = na<double>();
    // E4 tests/test_ta_extremes_edge.cpp:68
    results.run("highest after na", [&](Row& r) {
        consecutive<PineFixedHighest>(r, 3, {5.0, 9.0, 2.0, 1.0, 1.0, 1.0, missing, 0.5},
                                     {missing, missing, 9.0, 9.0, 2.0, 1.0, 1.0, 1.0});
    });
    // E4 tests/test_ta_extremes_edge.cpp:90
    results.run("lowest after na", [&](Row& r) {
        consecutive<PineFixedLowest>(r, 3, {5.0, 1.0, 9.0, 8.0, 7.0, 6.0, missing, 10.0},
                                    {missing, missing, 1.0, 1.0, 7.0, 6.0, 6.0, 6.0});
    });
    // E4 tests/test_ta_extremes_edge.cpp:119
    results.run("highest offset on na", [&](Row& r) {
        consecutive<PineFixedHighestBars>(r, 4, {1.0, 2.0, 3.0, 7.0, 4.0, 5.0, 6.0, 3.0, missing},
                                         {missing, missing, missing, 0.0, -1.0, -2.0, -3.0, -1.0, -2.0});
    });
    // E4 tests/test_ta_extremes_edge.cpp:143
    results.run("lowest offset on na", [&](Row& r) {
        consecutive<PineFixedLowestBars>(r, 4, {9.0, 8.0, 7.0, 1.0, 5.0, 6.0, 4.0, 3.0, missing},
                                        {missing, missing, missing, 0.0, -1.0, -2.0, -3.0, 0.0, -1.0});
    });
    // E4 tests/test_ta_history_cache.cpp:436
    results.run("first series high at the lookback limit", [](Row& r) {
        using pineforge::WindowCacheCapacity;
        for (auto capacity : {WindowCacheCapacity{0}, WindowCacheCapacity{1}, WindowCacheCapacity{2},
                              WindowCacheCapacity{64}, WindowCacheCapacity{}}) {
            pineforge::WindowCacheScope cache(capacity);
            const pineforge::detail::TaLookbackScope limit(15000);
            BarContextScope scope(16000, 0);
            SeriesHighest high;
            r.expect(16000, high.compute(7.0, 15001), 7.0, 0.0);
        }
    });
}

}  // namespace

int main() {
    Results results;
    cadence_rows(results);
    every_bar_rows(results);
    sparse_rows(results);
    missing_rows(results);
    walk_back_rows(results);
    edge_rows(results);
    return results.failures ? 1 : 0;
}
