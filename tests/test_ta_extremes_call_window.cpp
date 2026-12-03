/*
 * Window extremes at every-bar and sparse call sites, as
 * measured on TradingView with owned scripts on 2026-12-03.
 *
 * A site keeps the last length present values it received. A missing input
 * adds nothing. The answer is na during chart warmup (bar_index - origin
 * < length - 1) or when the window is empty. Otherwise even a partial window
 * answers its extreme. The newest equal value wins; the offset is its chart
 * bar minus the current chart bar, including bars where the site did not run.
 */

#include <cmath>
#include <cstdio>
#include <deque>
#include <vector>

#include <pineforge/ta.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>

using namespace pineforge;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                          \
        } else {                                                               \
            ++g_pass;                                                          \
        }                                                                      \
    } while (0)

static bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

// Bitwise-equal-or-both-na: the identity the every-bar proofs demand.
static bool same(double a, double b) {
    if (is_na(a) || is_na(b)) return is_na(a) && is_na(b);
    return a == b;
}

static double synthetic_high(int b) {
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
static const int kNumHighs = 90;

// Expected sizes encode round(extremum * 100), with 1 for warmup na.
// Re-measured on TradingView with owned scripts on 2026-12-03: at a 9-bar call cadence, ta.highest(high, 5) and ta.lowest(low, 5) return the extreme of the last 5 calls on every call where that differs from the earlier slot-ring reading (NYSE:F and BTCUSDT daily); this supersedes the 2026-09-03 reading.
// Bar 48: max(115, 145, 165, 125, 150) = 165 at bar 30; size 16500.
// Bar 84: max(150, 175, 210, 200, 185) = 210 at bar 66; size 21000.
static const int kTvSizesCadence9[10] = {1, 12000, 14500, 16500, 16500, 16500,
                                       17500, 21000, 21000, 21000};

static int tv_size(double v) {
    return is_na(v) ? 1 : static_cast<int>(std::llround(v * 100.0));
}

// Every-bar reference: count chart bars for warmup and retain only present
// values. A replacement tick starts with the window from before its bar.
template <bool Maximum>
class RefExtreme {
    int length_;
    int bars_seen_ = 0;
    std::deque<double> values_, before_bar_;

    double sample(double src) {
        if (!is_na(src)) {
            values_.push_back(src);
            if (static_cast<int>(values_.size()) > length_) values_.pop_front();
        }
        if (bars_seen_ < length_) return na<double>();
        double best = na<double>();
        for (double v : values_) {
            if (is_na(best) || (Maximum ? v > best : v < best)) best = v;
        }
        return best;
    }

public:
    explicit RefExtreme(int length) : length_(length) {}
    double compute(double src) {
        before_bar_ = values_;
        ++bars_seen_;
        return sample(src);
    }
    double recompute(double src) {
        if (bars_seen_ == 0) return compute(src);
        values_ = before_bar_;
        return sample(src);
    }
};

using RefHighest = RefExtreme<true>;
using RefLowest = RefExtreme<false>;

// Deterministic LCG series; `na_every` > 0 plants an na gap every that many
// bars (0 = gap-free).
static std::vector<double> make_series(int n, unsigned seed, int na_every) {
    std::vector<double> out;
    out.reserve(static_cast<std::size_t>(n));
    unsigned x = seed;
    for (int i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        double v = 100.0 + static_cast<double>((x >> 8) % 100000) / 1000.0;
        if (na_every > 0 && (i % na_every) == na_every - 1) v = na<double>();
        out.push_back(v);
    }
    return out;
}

// --- Highest: warmup na, full-window value, eviction, na-input ---
static void test_highest_warmup_evict_na() {
    std::printf("test_highest_warmup_evict_na\n");
    ta::Highest hi(3, ta::ExtremeWindow::CallWindow);

    // Fewer than `length` bars -> na (covers size<length guard).
    CHECK(is_na(hi.compute(5.0)));   // size 1 < 3
    CHECK(is_na(hi.compute(9.0)));   // size 2 < 3

    // Third bar fills the window -> finite max over {5,9,2} = 9.
    double v = hi.compute(2.0);
    CHECK(!is_na(v));
    CHECK(near(v, 9.0));

    // Now slide: feeding three more small values must EVICT the 9 (pop_front).
    // If the window did not evict, max would stay 9.
    CHECK(near(hi.compute(1.0), 9.0));  // window {9,2,1} -> still 9
    CHECK(near(hi.compute(1.0), 2.0));  // window {2,1,1} -> 9 evicted, max 2
    CHECK(near(hi.compute(1.0), 1.0));  // window {1,1,1} -> all evicted, max 1

    // A missing input leaves the present values in the window, as
    // measured on TradingView with owned scripts on 2026-12-03.
    CHECK(near(hi.compute(na<double>()), 1.0));  // {1, 1, 1}: max 1
    CHECK(near(hi.compute(0.5), 1.0));           // {1, 1, 0.5}: max 1
}

// --- Lowest: warmup na, full-window value, eviction, na-input ---
static void test_lowest_warmup_evict_na() {
    std::printf("test_lowest_warmup_evict_na\n");
    ta::Lowest lo(3, ta::ExtremeWindow::CallWindow);

    CHECK(is_na(lo.compute(5.0)));   // size 1 < 3
    CHECK(is_na(lo.compute(1.0)));   // size 2 < 3

    double v = lo.compute(9.0);      // window {5,1,9} -> min 1
    CHECK(!is_na(v));
    CHECK(near(v, 1.0));

    // Slide and evict the 1 (the running minimum).
    CHECK(near(lo.compute(8.0), 1.0));   // {1,9,8} -> still 1
    CHECK(near(lo.compute(7.0), 7.0));   // {9,8,7} -> 1 evicted, min 7
    CHECK(near(lo.compute(6.0), 6.0));   // {8,7,6} -> min 6

    CHECK(near(lo.compute(na<double>()), 6.0));  // {8, 7, 6}: min 6
    CHECK(near(lo.compute(10.0), 6.0));          // {7, 6, 10}: min 6
}

// --- HighestBars: warmup na, offset semantics, eviction ---
static void test_highest_bars_offset_and_evict() {
    std::printf("test_highest_bars_offset_and_evict\n");
    ta::HighestBars hb(4, ta::ExtremeWindow::CallWindow);

    // Warmup: 3 bars < length 4 -> na.
    CHECK(is_na(hb.compute(1.0)));
    CHECK(is_na(hb.compute(2.0)));
    CHECK(is_na(hb.compute(3.0)));

    // 4th bar fills window {1,2,3,7}. Max is the most-recent bar (index 3),
    // offset = 3 - (4-1) = 0.
    CHECK(near(hb.compute(7.0), 0.0));

    // Window {2,3,7,4}: max 7 at index 2, offset = 2 - 3 = -1.
    CHECK(near(hb.compute(4.0), -1.0));
    // Window {3,7,4,5}: max 7 at index 1, offset = 1 - 3 = -2.
    CHECK(near(hb.compute(5.0), -2.0));
    // Window {7,4,5,6}: max 7 at index 0, offset = 0 - 3 = -3.
    CHECK(near(hb.compute(6.0), -3.0));
    // Window {4,5,6,3}: the 7 is EVICTED here (pop_front). New max 6 at idx 2,
    // offset = 2 - 3 = -1. If eviction did not occur, max would still be 7.
    CHECK(near(hb.compute(3.0), -1.0));

    CHECK(near(hb.compute(na<double>()), -2.0));  // {4, 5, 6, 3}: max 6 at bar 6; 6 - 8 = -2
}

// --- LowestBars: warmup na, offset semantics, eviction ---
static void test_lowest_bars_offset_and_evict() {
    std::printf("test_lowest_bars_offset_and_evict\n");
    ta::LowestBars lb(4, ta::ExtremeWindow::CallWindow);

    CHECK(is_na(lb.compute(9.0)));
    CHECK(is_na(lb.compute(8.0)));
    CHECK(is_na(lb.compute(7.0)));

    // Window {9,8,7,1}: min at index 3, offset = 3 - 3 = 0.
    CHECK(near(lb.compute(1.0), 0.0));
    // Window {8,7,1,5}: min 1 at index 2, offset = -1.
    CHECK(near(lb.compute(5.0), -1.0));
    // Window {7,1,5,6}: min 1 at index 1, offset = -2.
    CHECK(near(lb.compute(6.0), -2.0));
    // Window {1,5,6,4}: min 1 at index 0, offset = -3.
    CHECK(near(lb.compute(4.0), -3.0));
    // Window {5,6,4,3}: the 1 is EVICTED. New min 3 at index 3, offset = 0.
    CHECK(near(lb.compute(3.0), 0.0));

    CHECK(near(lb.compute(na<double>()), -1.0));  // {5, 6, 4, 3}: min 3 at bar 7; 7 - 8 = -1
}

static void test_cadence9_pin() {
    std::printf("test_cadence9_pin\n");
    ta::Highest hi(5, ta::ExtremeWindow::CallWindow);
    int call = 0;
    for (int b = 0; b < kNumHighs; ++b) {
        ta::BarContextScope scope(b, 0);
        if (b % 9 != 3) continue;
        double v = hi.compute(synthetic_high(b));
        CHECK(call < 10);
        if (call < 10) CHECK(tv_size(v) == kTvSizesCadence9[call]);
        // At bar 48 the five calls run from bar 12 to bar 48; bar 30 still holds the high.
        if (call == 5) CHECK(near(v, 165.0));
        ++call;
    }
    CHECK(call == 10);
}

static void test_na_until_bar_length_minus_1() {
    std::printf("test_na_until_bar_length_minus_1\n");
    // Only four calls have run: bars 2, 4, 5 and 8 supply 7, 3, 2 and 1.
    // Chart warmup is over, so the high is 7 from bar 2.
    {
        ta::Highest sparse(5, ta::ExtremeWindow::CallWindow);
        { ta::BarContextScope scope(2, 0); sparse.compute(7.0); }
        { ta::BarContextScope scope(4, 0); sparse.compute(3.0); }
        { ta::BarContextScope scope(5, 0); sparse.compute(2.0); }
        { ta::BarContextScope scope(8, 0); CHECK(near(sparse.compute(1.0), 7.0)); }
    }
}

// --- Offsets refer to the chart bar of the winning call ---

static void test_extreme_offsets_use_chart_bars() {
    std::printf("test_extreme_offsets_use_chart_bars\n");
    // The first cell is unused during warmup. At bar 10, 120 on bar 3 wins: 3 - 10.
    // Bars 17, 24 and 31 set new highs. Bar 31 stays highest at 38, 45, 52 and 59:
    // subtract each current chart bar from 31. Bar 66 sets a new high; negation mirrors it.
    static const double kExpect[10] = {0, -7, 0, 0, 0, -7, -14, -21, -28, 0};
    ta::HighestBars hb(5, ta::ExtremeWindow::CallWindow);
    ta::LowestBars lb(5, ta::ExtremeWindow::CallWindow);
    int call = 0;
    for (int b = 0; b < 70; ++b) {
        ta::BarContextScope scope(b, 0);
        if (b % 7 != 3) continue;
        double v = hb.compute(synthetic_high(b));
        double w = lb.compute(-synthetic_high(b));
        if (call == 0) {
            CHECK(is_na(v));
            CHECK(is_na(w));
        } else {
            CHECK(near(v, kExpect[call]));
            CHECK(near(w, kExpect[call]));   // mirror: lowestbars(-x) == highestbars(x)
        }
        ++call;
    }
    CHECK(call == 10);

    // The newest equal extreme wins, as measured on TradingView with owned scripts on 2026-12-03.
    // Both the high of 9 and the low of 1 occur at bars 1 and 2; at bar 3 their offset is 2 - 3.
    {
        ta::HighestBars t(4, ta::ExtremeWindow::CallWindow);
        ta::LowestBars u(4, ta::ExtremeWindow::CallWindow);
        double xs[4] = {5.0, 9.0, 9.0, 1.0};
        double ys[4] = {5.0, 1.0, 1.0, 9.0};
        double v = na<double>(), w = na<double>();
        for (int b = 0; b < 4; ++b) {
            ta::BarContextScope scope(b, 0);
            v = t.compute(xs[b]);
            w = u.compute(ys[b]);
        }
        CHECK(near(v, -1.0));
        CHECK(near(w, -1.0));
        ta::HighestBars t2(4, ta::ExtremeWindow::CallWindow);
        for (int b = 0; b < 4; ++b) v = t2.compute(xs[b]);
        CHECK(near(v, -1.0));
    }

    // At bar 1 only 9 is present and the chart is still warming up.
    // The missing input takes no place in the window but its chart bar counts.
    {
        ta::HighestBars t(3, ta::ExtremeWindow::CallWindow);
        double v = na<double>();
        double xs[4] = {9.0, na<double>(), 7.0, 2.0};
        for (int b = 0; b < 4; ++b) {
            ta::BarContextScope scope(b, 0);
            v = t.compute(xs[b]);
            if (b == 1) CHECK(is_na(v));
        }
        CHECK(near(v, -3.0));   // {9, 7, 2}: max 9 at bar 0; 0 - 3 = -3
    }
}

// --- Every-bar callers: byte-identical to the deque, in every mode ---

// mode 0: no context installed (standalone / unit-test cadence)
// mode 1: chart context, bars 0..n-1, origin 0
// mode 2: chart context after a bar_index_offset: bars 1000.., origin 1000
// Every third bar also issues a recompute() with a different value (bar
// magnifier / lookahead partial ticks) before moving on.
template <class Ring, class Ref>
static void every_bar_identity(int length, int mode, int na_every, unsigned seed) {
    const int n = 257;
    std::vector<double> xs = make_series(n, seed, na_every);
    std::vector<double> ys = make_series(n, seed ^ 0x9e3779b9u, na_every);
    Ring ring(length, ta::ExtremeWindow::CallWindow);
    Ref ref(length);
    for (int b = 0; b < n; ++b) {
        long long bar = mode == 2 ? 1000 + b : b;
        long long origin = mode == 2 ? 1000 : 0;
        if (mode == 0) {
            CHECK(same(ring.compute(xs[b]), ref.compute(xs[b])));
            if (b % 3 == 2) CHECK(same(ring.recompute(ys[b]), ref.recompute(ys[b])));
        } else {
            ta::BarContextScope scope(bar, origin);
            CHECK(same(ring.compute(xs[b]), ref.compute(xs[b])));
            if (b % 3 == 2) CHECK(same(ring.recompute(ys[b]), ref.recompute(ys[b])));
        }
    }
}

static void test_every_bar_identity() {
    std::printf("test_every_bar_identity\n");
    for (int length : {1, 2, 3, 5, 8, 13, 50}) {
        for (int mode = 0; mode < 3; ++mode) {
            // At length 5 the gap on bar 6 keeps bars 1..5; Highest takes their max.
            every_bar_identity<ta::Highest, RefHighest>(length, mode, 7, 17u + length);
            // Lowest takes the min of those kept bars, including the replacement ticks.
            every_bar_identity<ta::Lowest, RefLowest>(length, mode, 7, 29u + length);
        }
    }
}

// The ten calls on bars 37..46 exclude bar 3's low of 90.
// Bar 42 holds 110; the later calls through bar 52 still include it.
static void test_sparse_low_reads_last_ten_calls() {
    std::printf("test_sparse_low_reads_last_ten_calls\n");
    ta::Lowest lo(10, ta::ExtremeWindow::CallWindow);
    auto low_at = [](int b) {
        if (b == 3) return 90.0;
        if (b < 4) return 95.0;
        if (b == 42) return 110.0;
        if (b >= 37 && b <= 46) return 120.0;
        return 130.0;                       // bars 48..52
    };
    auto executes = [](int b) {
        const int m = b % 49;
        return m < 4 || (m >= 37 && m < 47) || m == 48 || (b >= 49 && b <= 52);
    };
    for (int b = 0; b <= 52; ++b) {
        ta::BarContextScope scope(b, 0);
        if (!executes(b)) continue;
        const double v = lo.compute(low_at(b));
        if (b < 9) CHECK(is_na(v));                     // Calls on bars 0..3 precede chart warmup.
        if (b == 46) CHECK(near(v, 110.0));              // Bars 37..46: bar 42 is below the other 120s.
        if (b >= 48 && b <= 51) CHECK(near(v, 110.0));   // Each new 130 replaces a 120 before bar 42.
        if (b == 52) CHECK(near(v, 110.0));              // Bars 42..46 and 48..52: bar 42 is still the low.
    }
}

// Re-measured on TradingView with owned scripts on 2026-12-03: after a 17-bar run and a 50-bar gap, ta.lowest(low, 10) takes the minimum of the last nine calls and the new run's first call; this supersedes the earlier reading.
static void run_eth88_geometry(double run_start_low, double expected) {
    ta::Lowest lo(10, ta::ExtremeWindow::CallWindow);
    for (int b = 0; b <= 87; ++b) {
        ta::BarContextScope scope(b, 0);
        const bool in_run = b >= 20 && b <= 36;
        if (!in_run && b != 87) continue;
        double src;
        if (b == 26) src = 2641.73;                       // The seventh call supplies the early low.
        else if (in_run) src = 2650.47 + (b % 3) * 0.5;   // minimum 2650.47 at bars 21, 24, ...
        else src = run_start_low;                         // Bar 87 joins the nine calls on bars 28..36.
        const double v = lo.compute(src);
        if (b == 35) CHECK(near(v, 2641.73));             // Bars 26..35 still include the early low.
        if (b == 36) CHECK(near(v, 2650.47));             // Bars 27..36: the minimum is on bars divisible by three.
        if (b == 87) CHECK(near(v, expected));
    }
}

static void test_run_start_low_keeps_previous_calls() {
    std::printf("test_run_start_low_keeps_previous_calls\n");
    run_eth88_geometry(2648.62, 2648.62);   // Bar 87 is below the low of bars 28..36.
    run_eth88_geometry(2652.00, 2650.47);   // Bars 30, 33 and 36 are below bar 87.
    CHECK(!ta::bar_context().installed);
}

// Each four-bar block supplies na, base+6, base and base+9, with base=200+10*(b/4).
// Warmup follows the chart. Afterward a gap leaves the last five present calls in place.
static double synthetic_low(int b) {
    static const double kWithinBlock[4] = {0.0, 6.0, 0.0, 9.0};
    return 200.0 + (b / 4) * 10.0 + kWithinBlock[b % 4];
}
// Odd-bar signals: qty = 1 + 100 * extremum, na -> 7.
// After warmup, the high is the current odd bar's value. Both initial lows
// come from bar 2; from bar 9 the five present calls give the low at b-6
// for b = 4g+1 and at b-5 for b = 4g+3.
static const int kSyntheticV[20] = {
    7, 7,            // Bars 1 and 3: chart warmup.
    20001, 20001,    // Bars 5 and 7: bar 2 supplies 200 to both.
    20901, 21001,    // Bars 9 and 11: bars 3 and 6 supply 209 and 210.
    21901, 22001,    // Bars 13 and 15: bars 7 and 10 supply 219 and 220.
    22901, 23001,    // Bars 17 and 19: bars 11 and 14 supply 229 and 230.
    23901, 24001,    // Bars 21 and 23: bars 15 and 18 supply 239 and 240.
    24901, 25001,    // Bars 25 and 27: bars 19 and 22 supply 249 and 250.
    25901, 26001,    // Bars 29 and 31: bars 23 and 26 supply 259 and 260.
    26901, 27001,    // Bars 33 and 35: bars 27 and 30 supply 269 and 270.
    27901, 28001};   // Bars 37 and 39: bars 31 and 34 supply 279 and 280.
static const int kSyntheticH[20] = {
    7, 7, 21601, 21901, 22601, 22901, 23601, 23901, 24601, 24901,
    25601, 25901, 26601, 26901, 27601, 27901, 28601, 28901, 29601, 29901};

static bool matches_qty(double v, int qty) {
    if (qty == 7) return is_na(v);
    if (is_na(v)) return false;
    return std::fabs(v - (qty - 1) / 100.0) <= 0.0051;   // round(v * 100) resolution
}

static void test_everybar_extremes_skip_na() {
    std::printf("test_everybar_extremes_skip_na\n");
    for (int mode = 0; mode < 2; ++mode) {          // 0: standalone cadence, 1: chart context
        ta::Lowest lo(5, ta::ExtremeWindow::CallWindow);
        ta::Highest hi(5, ta::ExtremeWindow::CallWindow);
        int entry = 0;
        for (int b = 0; b < 42; ++b) {
            const double x = (b % 4 == 0) ? na<double>() : synthetic_low(b);
            double v, h;
            if (mode == 0) {
                v = lo.compute(x);
                h = hi.compute(x);
            } else {
                ta::BarContextScope scope(b, 0);
                v = lo.compute(x);
                h = hi.compute(x);
            }
            if (b % 4 == 0) {
                // Bar 0 has no values. Bar 4 keeps bars 1..3; later gaps keep
                // b-6, b-5, b-3, b-2, b-1. The low is at b-6 and the high at b-1.
                const int low_bar = b == 4 ? 2 : b - 6;
                CHECK(b == 0 ? is_na(v) : near(v, synthetic_low(low_bar)));
                CHECK(b == 0 ? is_na(h) : near(h, synthetic_low(b - 1)));
            }
            if (b % 2 == 1 && b <= 39) {   // bar 41's signal has no next bar to fill on
                CHECK(entry < 20);
                if (entry < 20) {
                    CHECK(matches_qty(v, kSyntheticV[entry]));   // Encoded low of the newest five present calls, or fewer.
                    CHECK(matches_qty(h, kSyntheticH[entry]));
                }
                ++entry;
            }
            if (b >= 4 && b % 4 == 1) {
                // The new value is the high. Bar 5 keeps bar 2's low; later windows start at b-6.
                CHECK(near(v, synthetic_low(b == 5 ? 2 : b - 6)) && near(h, x));
            }
            if (b == 9) { CHECK(near(v, 209.0)); CHECK(near(h, 226.0)); }   // {209,216,210,219,226}
            if (b == 11) { CHECK(near(v, 210.0)); CHECK(near(h, 229.0)); }  // {210,219,226,220,229}
        }
        CHECK(entry == 20);
    }
    CHECK(!ta::bar_context().installed);
}

// Call i is at bar 5+13*i. Bar 5 is still warming up, but its 200 is kept.
// The positive input rises by 20 each call, so its low is the value on call
// max(0, i-9): 200 through call 9, then 220, 240 and 260 on calls 10..12.
static int synthetic_call_bar(int i) { return 5 + 13 * i; }
static double synthetic_positive_call(int i) { return 200.0 + 20.0 * i; }
static const double kSyntheticLowestLow[13] = {
    NAN, 200, 200, 200, 200, 200, 200, 200, 200, 200, 220, 240, 260};
static const double kSyntheticOsc[13] = {
    6, -8, -12, -20, -4, 10, 14, -6, -16, -2, -10, -18, -24};
// After warmup the lows are -8 and -12, then -20 from call 3. Call 8
// still includes calls 0..8. Call 3 stays lowest through call 11; call 12 supplies -24.
static const double kSyntheticLowestOsc[13] = {
    NAN, -8, -12, -20, -20, -20, -20, -20, -20, -20, -20, -20, -24};

static void test_cadence13_minimum_of_present_calls() {
    std::printf("test_cadence13_minimum_of_present_calls\n");
    ta::Lowest lo(10, ta::ExtremeWindow::CallWindow);
    ta::Lowest lo_osc(10, ta::ExtremeWindow::CallWindow);
    for (int i = 0; i < 13; ++i) {
        ta::BarContextScope scope(synthetic_call_bar(i), 0);
        const double v = lo.compute(synthetic_positive_call(i));
        const double w = lo_osc.compute(kSyntheticOsc[i]);
        if (i == 0) { CHECK(is_na(v)); CHECK(is_na(w)); continue; }
        CHECK(!is_na(v) && near(v, kSyntheticLowestLow[i], 0.051));
        CHECK(!is_na(w) && near(w, kSyntheticLowestOsc[i], 0.006));
        if (i >= 1 && i <= 9) CHECK(near(v, 200.0));  // Call 0 still holds the low.
        if (i >= 1) CHECK(w < 0.0);                   // Each warm oscillator window includes a negative value.
    }
}

// Designed values follow the rule measured on TradingView with owned scripts on 2026-12-03.
// Each site starts empty. Present inputs begin on calls 1, 2, 5, 2 and 4 respectively.
static double synthetic_na_first_source(int s, int i) {
    static const int kLeadingNa[5] = {1, 2, 5, 2, 4};
    static const double kSigned[2][13] = {
        {NAN, NAN, -24, -14, -2, -6, 12, -4, -8, 4, -32, -20, -48},
        {NAN, NAN, NAN, NAN, -16, -6, 8, -4, -10, 2, -36, -40, -72},
    };
    if (i < kLeadingNa[s]) return na<double>();
    // Site A dips from 520 to 510, still above the 420 kept from call 1.
    if (s == 0 && i == 7) return 510.0;
    return s < 3 ? 400.0 + 100.0 * s + 20.0 * i : kSigned[s - 3][i];
}
static const double kNaFirstExpected[5][13] = {
    // A: call 1's 420 wins through call 10. Calls 11 and 12 start at calls 2 and 3.
    {NAN, 420, 420, 420, 420, 420, 420, 420, 420, 420, 420, 440, 460},
    // B: call 2's 540 wins through call 11. Call 12 starts at call 3's 560.
    {NAN, NAN, 540, 540, 540, 540, 540, 540, 540, 540, 540, 540, 560},
    // E: the eight present inputs all fit; call 5's 700 is the lowest.
    {NAN, NAN, NAN, NAN, NAN, 700, 700, 700, 700, 700, 700, 700, 700},
    // F: call 2's -24 wins until call 10 supplies -32, then call 12 supplies -48.
    {NAN, NAN, -24, -24, -24, -24, -24, -24, -24, -24, -32, -32, -48},
    // G: call 4's -16 wins through call 9; the last three values each set a new low.
    {NAN, NAN, NAN, NAN, -16, -16, -16, -16, -16, -16, -36, -40, -72},
};
static const double kNaFirstTol[5] = {0.051, 0.051, 0.051, 0.0051, 0.0051};   // retained 0.1 / 0.01 resolution

static void test_lowest_skips_leading_na() {
    std::printf("test_lowest_skips_leading_na\n");
    for (int s = 0; s < 5; ++s) {
        ta::Lowest lo(10, ta::ExtremeWindow::CallWindow);
        ta::LowestBars lb(10, ta::ExtremeWindow::CallWindow);
        for (int i = 0; i < 13; ++i) {
            ta::BarContextScope scope(synthetic_call_bar(i), 0);
            const double v = lo.compute(synthetic_na_first_source(s, i));
            const double k = lb.compute(synthetic_na_first_source(s, i));
            if (is_na(kNaFirstExpected[s][i])) {
                CHECK(is_na(v));
                CHECK(is_na(k));
            } else {
                CHECK(!is_na(v) && near(v, kNaFirstExpected[s][i], kNaFirstTol[s]));
                CHECK(!is_na(k));
            }
            if (s == 0) {
                // Call i is on chart bar 5+13*i. Use the chart bar of the kept low.
                if (i == 1) CHECK(near(k, 0.0));      // Only 420, on bar 18.
                if (i == 2) CHECK(near(k, -13.0));    // 420: 18 - 31.
                if (i == 6) CHECK(near(k, -65.0));    // 420: 18 - 83.
                if (i == 8) CHECK(near(k, -91.0));    // 420: 18 - 109.
                if (i == 12) CHECK(near(k, -117.0));  // Calls 3..12: 460 on bar 44, 44 - 161.
            }
        }
    }
    // Site A's first three calls leave {}, {420}, then {420, 440}.
    {
        ta::Lowest lo(10, ta::ExtremeWindow::CallWindow);
        { ta::BarContextScope scope(5, 0);  CHECK(is_na(lo.compute(na<double>()))); }
        { ta::BarContextScope scope(18, 0); CHECK(near(lo.compute(420.0), 420.0)); }
        { ta::BarContextScope scope(31, 0); CHECK(near(lo.compute(440.0), 420.0)); }
    }
}

// Designed values follow the rule measured on TradingView with owned scripts on 2026-12-03.
// Both sites skip their initial na inputs. The low moves from 6 to 4 to 3,
// then to 1 and -8. The high starts at 8 and reaches 20 at bar 195.
// At bar 240 the highs {8, 5, 2, 20, 6, 7, 2} still fit the window.
// Bar 273 adds -4. All eight values fit, so bar 195 still holds the high.
struct MlCall { int bar; bool low_ring; double osc; double designed; };
static const MlCall kMlCalls[32] = {
    {18, false, NAN, NAN},      {25, true, NAN, NAN},       {28, false, NAN, NAN},
    {35, true, NAN, NAN},       {41, false, NAN, NAN},      {45, true, NAN, NAN},
    {50, false, NAN, NAN},      {52, true, NAN, NAN},       {57, false, NAN, NAN},
    {67, true, NAN, NAN},       {70, false, NAN, NAN},      {74, true, NAN, NAN},
    {80, true, NAN, NAN},       {84, false, NAN, NAN},      {89, true, NAN, NAN},
    {96, false, NAN, NAN},
    {104, true, 6, 6},    {147, false, 8, 8},    {153, true, 4, 4},
    {165, false, 5, 8},   {168, true, 3, 3},     {177, false, 2, 8},   // 5 and 2 are below bar 147's 8.
    {195, false, 20, 20}, {198, true, 16, 3},    {218, false, 6, 20},  // 16 keeps the low of 3; 6 keeps the high of 20.
    {220, true, 10, 3},   {227, false, 7, 20},   {231, true, 5, 3},    // 10 and 5 keep bar 168's low; 7 keeps bar 195's high.
    {240, false, 2, 20},  {241, true, 1, 1},     {255, true, -8, -8},  // 2 keeps the high; 1 and -8 set new lows.
    {273, false, -4, 20},
};

static void test_market_logic_replica_pin() {
    std::printf("test_market_logic_replica_pin\n");
    ta::Lowest lo(11, ta::ExtremeWindow::CallWindow);
    ta::Highest hi(11, ta::ExtremeWindow::CallWindow);
    int ok = 0;
    for (const MlCall& c : kMlCalls) {
        ta::BarContextScope scope(c.bar, 0);
        const double v = c.low_ring ? lo.compute(c.osc) : hi.compute(c.osc);
        const bool hit = is_na(c.designed) ? is_na(v) : (!is_na(v) && near(v, c.designed, 0.0007));
        CHECK(hit);
        ok += hit;
        if (c.bar == 240) CHECK(!is_na(v) && near(v, 20.0, 1e-6));   // Bar 195's 20 exceeds all six other highs.
        if (c.bar == 273) CHECK(!is_na(v) && near(v, 20.0));         // -4 is below bar 195's 20.
    }
    CHECK(ok == 32);
}

// The offset is the winning value's chart bar minus the current chart bar.
static void test_extreme_offsets_and_range_skip_na() {
    std::printf("test_extreme_offsets_and_range_skip_na\n");
    // At bar 5 the five present values are {9, 8, 7, 2, 1}. The high is
    // on bar 0 (offset -5); the low is on bar 5 (offset 0).
    {
        ta::HighestBars hb(5, ta::ExtremeWindow::CallWindow);
        ta::LowestBars lb(5, ta::ExtremeWindow::CallWindow);
        const double xs[6] = {9.0, 8.0, na<double>(), 7.0, 2.0, 1.0};
        double h = na<double>(), l = na<double>();
        for (int b = 0; b < 6; ++b) {
            ta::BarContextScope scope(b, 0);
            h = hb.compute(xs[b]);
            l = lb.compute(xs[b]);
            if (b == 2) { CHECK(is_na(h)); CHECK(is_na(l)); }
        }
        CHECK(near(h, -5.0));
        CHECK(near(l, 0.0));
    }
    // At bar 5 Range has the same five present values: high 9 minus low 1.
    {
        ta::Range r(5, ta::ExtremeWindow::CallWindow);
        const double xs[6] = {9.0, 8.0, na<double>(), 7.0, 2.0, 1.0};
        double v = na<double>();
        for (int b = 0; b < 6; ++b) {
            ta::BarContextScope scope(b, 0);
            v = r.compute(xs[b]);
            if (b == 2) CHECK(is_na(v));
        }
        CHECK(near(v, 8.0));
    }
    // Leading na calls add nothing. The first present value sets both
    // extremes to 50; the next value of 60 gives a nonzero range.
    {
        ta::Stoch st(3, ta::ExtremeWindow::CallWindow);
        CHECK(is_na(st.compute(na<double>(), na<double>(), na<double>())));
        CHECK(is_na(st.compute(na<double>(), na<double>(), na<double>())));
        CHECK(is_na(st.compute(na<double>(), na<double>(), na<double>())));
        CHECK(is_na(st.compute(50.0, 50.0, 50.0)));            // hi == lo -> division by zero -> na
        CHECK(near(st.compute(60.0, 60.0, 60.0), 100.0));      // window {50, 60}: (60 - 50) / 10
    }
}

// Present calls are 13 chart bars apart, starting on bar 5. A missing call
// between them leaves the same ten most recent present values (or fewer).
// Rising values put the low on the oldest kept bar; falling values put it on the newest.
static void test_sparse_low_skips_na_source() {
    std::printf("test_sparse_low_skips_na_source\n");
    for (int falling = 0; falling < 2; ++falling) {
        ta::Lowest lo(10, ta::ExtremeWindow::CallWindow);
        int checked = 0;
        for (int b = 0; b <= 200; ++b) {
            ta::BarContextScope scope(b, 0);
            const bool valid_call = b % 13 == 5;
            const bool na_call = b >= 100 && b % 13 == 6;
            if (!valid_call && !na_call) continue;
            if (na_call) {
                const int newest = b - 1;  // The preceding chart bar supplied the last present value.
                const int oldest = newest < 5 + 9 * 13 ? 5 : newest - 9 * 13;
                CHECK(near(lo.compute(na<double>()), falling ? 3000.0 - newest : 3000.0 + oldest));
                continue;
            }
            const double src = falling ? 3000.0 - b : 3000.0 + b;
            const double v = lo.compute(src);
            if (b >= 122) {
                // Falling values reach their low at b; rising values at b - 9*13, the oldest call.
                CHECK(near(v, falling ? src : 3000.0 + (b - 9 * 13)));
                ++checked;
            }
        }
        CHECK(checked == 7);
    }
    CHECK(!ta::bar_context().installed);
}

// Range under CallWindow waits for length present calls, as measured on
// TradingView with owned scripts on 2026-12-03.
static void test_range_waits_for_length_calls() {
    std::printf("test_range_waits_for_length_calls\n");
    ta::Range range(5, ta::ExtremeWindow::CallWindow);
    const auto compute_at = [&](int bar, double value) {
        ta::BarContextScope chart(bar, 0);
        return range.compute(value);
    };
    CHECK(is_na(compute_at(0, 9.0)));  // Chart warmup; only 9 is present.
    {
        ta::BarContextScope chart(4, 0);
        CHECK(is_na(range.compute(3.0)));    // Chart warmup is over, but only {9, 3} are present.
        CHECK(is_na(range.recompute(5.0)));  // Replacing 3 leaves two values: {9, 5}.
    }
    CHECK(is_na(compute_at(11, na<double>())));  // The gap adds nothing to {9, 5}.
    CHECK(is_na(compute_at(13, 7.0)));           // Three present values: {9, 5, 7}.
    CHECK(is_na(compute_at(17, 6.0)));           // Four present values: {9, 5, 7, 6}.
    CHECK(near(compute_at(22, 8.0), 4.0));       // Five values: max 9 minus min 5.
    CHECK(near(compute_at(24, na<double>()), 4.0));  // The gap keeps the same five values.
}

static void test_sparse_range_length_forms() {
    const double missing = na<double>();
    struct Call {
        int bar;
        double value, range, high, low;
    };
    const Call calls[] = {
        {0,   4, missing, missing, missing}, // One value; all are na during chart warmup.
        {9,  -3, missing, 4, -3},            // 2 < 5; chart warmup is over, and -3 is below 4.
        {18,  8, missing, 8, -3},            // 3 < 5; 8 is the new high, -3 is still the low.
        {27, -6, missing, 8, -6},            // 4 < 5; -6 is the new low, 8 is still the high.
        {36,  2, 14,      8, -6},            // Five values; 2 is between the extremes, so Range is 8 - (-6).
    };
    ta::Range direct(5, ta::ExtremeWindow::CallWindow);
    source::FirstCallBound<ta::Range> bound;
    source::SeriesRange series;
    ta::Highest high(5, ta::ExtremeWindow::CallWindow);
    ta::Lowest low(5, ta::ExtremeWindow::CallWindow);
    for (const auto& call : calls) {
        ta::BarContextScope chart(call.bar, 0);
        CHECK(same(direct.compute(call.value), call.range));
        CHECK(same(bound.compute([] { return 5; }, call.value), call.range));
        CHECK(same(series.compute(call.value, 5), call.range));
        CHECK(same(high.compute(call.value), call.high));
        CHECK(same(low.compute(call.value), call.low));
    }
}

static void test_warmup_from_feed_origin() {
    std::printf("test_warmup_from_feed_origin\n");
    ta::Highest high(3, ta::ExtremeWindow::CallWindow);
    const double inputs[] = {1.0, 2.0, 0.5};
    for (int i = 0; i < 3; ++i) {
        ta::BarContextScope feed(7 + i, 7);
        // Bars 7 and 8 are still warming up. At bar 9 the high is 2 from bar 8.
        CHECK(same(high.compute(inputs[i]), i < 2 ? na<double>() : 2.0));
    }
}

static void test_nonpositive_length_has_no_extreme() {
    std::printf("test_nonpositive_length_has_no_extreme\n");
    ta::Highest zero(0, ta::ExtremeWindow::CallWindow);
    ta::Lowest negative(-2, ta::ExtremeWindow::CallWindow);
    for (int b = 0; b < 4; ++b) {
        ta::BarContextScope chart(b, 0);
        // Neither length describes a window that can keep a value.
        CHECK(is_na(zero.compute(1.0 + b)));
        CHECK(is_na(negative.compute(1.0 + b)));
    }
}

static void test_first_recompute_is_the_first_bar() {
    std::printf("test_first_recompute_is_the_first_bar\n");
    ta::Highest high(3, ta::ExtremeWindow::CallWindow);
    CHECK(is_na(high.recompute(9.0)));
    CHECK(is_na(high.recompute(8.0)));  // Replace 9 on bar 0; do not advance.
    CHECK(is_na(high.compute(3.0)));    // Bar 1 is still warming up.
    CHECK(near(high.compute(5.0), 8.0));  // Bar 2: max of {8, 3, 5}.

    ta::Lowest low(2, ta::ExtremeWindow::CallWindow);
    { ta::BarContextScope chart(0, 0); CHECK(is_na(low.recompute(2.0))); }
    { ta::BarContextScope chart(1, 0); CHECK(near(low.compute(5.0), 2.0)); }
}

static void test_nested_requested_window() {
    std::printf("test_nested_requested_window\n");
    constexpr int ratio = 4;
    const double gap = na<double>();
    // Each line supplies the four chart ticks of one requested bar.
    const double inputs[] = {
        9, 20, 7, 12,
        5, 4, gap, 8,
        3, gap, 2, 4,
        gap, gap, gap, gap,
        2, 7, 9, 8,
        15, 11, 6, 14,
        4, 3, 2, 5
    };
    ta::Highest chart_high(5, ta::ExtremeWindow::CallWindow);
    ta::Highest requested_high(3, ta::ExtremeWindow::CallWindow);
    ta::Highest even_high(3, ta::ExtremeWindow::CallWindow);
    RefHighest chart_ref(5), requested_ref(3), even_ref(3);
    double bucket_high = gap;
    for (int b = 0; b < static_cast<int>(sizeof(inputs) / sizeof(inputs[0])); ++b) {
        ta::BarContextScope chart(b, 0);
        const int tick = b % ratio;
        const int requested_bar = b / ratio;
        if (tick == 0) bucket_high = gap;
        if (!is_na(inputs[b])) bucket_high = std::fmax(bucket_high, inputs[b]);
        {
            ta::BarContextScope feed(requested_bar, 0);
            CHECK(ta::bar_context().installed && ta::bar_context().bar_index == requested_bar);
            // Partial ticks replace the current requested high. The first completed
            // highs are 20, 8, 4, na: bar 0's 20 still wins on requested bars 2 and 3.
            const double actual = tick == 0 ? requested_high.compute(bucket_high)
                                            : requested_high.recompute(bucket_high);
            const double expected = tick == 0 ? requested_ref.compute(bucket_high)
                                              : requested_ref.recompute(bucket_high);
            CHECK(same(actual, expected));
            if (tick == ratio - 1) {
                // The reference sees every requested bar for warmup, but only
                // even bars contribute values to this conditional site.
                const bool called = requested_bar % 2 == 0;
                const double expected_even = even_ref.compute(called ? bucket_high : gap);
                if (called) CHECK(same(even_high.recompute(bucket_high), expected_even));
            }
        }
        CHECK(ta::bar_context().installed && ta::bar_context().bar_index == b);
        CHECK(same(chart_high.compute(inputs[b]), chart_ref.compute(inputs[b])));
    }
    CHECK(!ta::bar_context().installed);
}

// Re-measured on TradingView with owned scripts on 2026-12-03: at a 13-bar call cadence, ta.lowest(low, 10), ta.highest(-close, 10) and ta.highest(high, 10) return the extreme of the last 10 calls, with no zero for an unwritten slot (BTCUSDT daily); this supersedes the 2026-09-04 reading.
static void test_cadence13_reads_last_ten_calls() {
    std::printf("test_cadence13_reads_last_ten_calls\n");
    // Designed values follow the rule measured on TradingView with owned scripts on 2026-12-03.
    constexpr int length = 10;
    ta::Lowest low(length, ta::ExtremeWindow::CallWindow);
    ta::Highest neg_high(length, ta::ExtremeWindow::CallWindow);
    ta::Highest high(length, ta::ExtremeWindow::CallWindow);
    int calls = 0;
    for (int b = 0; b <= 200; ++b) {
        if (b % 13 != 5) continue;
        ta::BarContextScope chart(b, 0);
        const double price = 100000.0 + b;
        const double l = low.compute(price);
        const double n = neg_high.compute(-price);
        const double h = high.compute(price);
        if (b < length - 1) {
            CHECK(is_na(l));
            CHECK(is_na(n));
            CHECK(is_na(h));
        } else {
            // The oldest kept call wins the low and its negative wins the
            // mirrored high. The rising positive high is always this call.
            const int oldest = calls < length ? 5 : b - 13 * (length - 1);
            const double oldest_price = 100000.0 + oldest;
            CHECK(near(l, oldest_price));
            CHECK(near(n, -oldest_price));
            CHECK(near(h, price));
        }
        ++calls;
    }
    CHECK(calls == 16);
}

int main() {
    test_range_waits_for_length_calls();
    test_sparse_range_length_forms();
    test_warmup_from_feed_origin();
    test_nonpositive_length_has_no_extreme();
    test_first_recompute_is_the_first_bar();
    test_nested_requested_window();
    test_cadence13_reads_last_ten_calls();
    test_highest_warmup_evict_na();
    test_lowest_warmup_evict_na();
    test_highest_bars_offset_and_evict();
    test_lowest_bars_offset_and_evict();
    test_cadence9_pin();
    test_na_until_bar_length_minus_1();
    test_extreme_offsets_use_chart_bars();
    test_every_bar_identity();
    test_sparse_low_reads_last_ten_calls();
    test_run_start_low_keeps_previous_calls();
    test_sparse_low_skips_na_source();
    test_everybar_extremes_skip_na();
    test_cadence13_minimum_of_present_calls();
    test_lowest_skips_leading_na();
    test_market_logic_replica_pin();
    test_extreme_offsets_and_range_skip_na();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
