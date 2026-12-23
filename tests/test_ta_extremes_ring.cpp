/*
 * test_ta_extremes_ring.cpp — window extremes at every-bar and sparse call
 * sites, and the per-context bar index installed by the engine.
 *
 * A call site reads the last `length` numbers it was given, each with its
 * chart bar. Warmup uses bar_index - origin, not the number of executions. A
 * missing value takes no place. Of equal values the newest wins; an offset is
 * the winner's bar minus the current one.
 *
 * Measured on TradingView with owned scripts (2026-12-02). Synthetic cadence
 * fixtures preserve skipped bars and offsets; every-bar callers are compared
 * with a deque.
 * NDEBUG-PROOF: CHECK increments a failure counter and main returns nonzero.
 */

#include <cmath>
#include <cstdio>
#include <deque>
#include <vector>

#include <pineforge/ta.hpp>
#include <pineforge/na.hpp>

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

// Invented highs: only cadence call sites need designed geometry; other
// bars follow a short periodic formula. Values are not a transformed tape.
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
// Cadence 7: 120 survives bar 10, new peaks 135/150/170 follow; bar 31's 170
// stays through four more calls, then bar 66's 210 replaces it.
// Cadence 9: bar 48 reads {115,145,165,125,150}, bar 84 {150,175,210,200,185}.
// expectation corrected: 15000 -> 16500 and 20000 -> 21000 at cadence 9,
// because the site reads its last five calls, not five places by bar.
static const int kTvSizesCadence7[13] = {1, 12000, 13500, 15000, 17000, 17000,
                                       17000, 17000, 17000, 21000, 21000, 21000, 21000};
static const int kTvSizesCadence9[10] = {1, 12000, 14500, 16500, 16500, 16500,
                                       17500, 21000, 21000, 21000};

static int tv_size(double v) {
    return is_na(v) ? 1 : static_cast<int>(std::llround(v * 100.0));
}

// --- The rule written out, as the every-bar reference ---

// Count bars for the warmup and keep the last `length` numbers with their
// bars. A replacement tick starts with the window from before its bar.
template <bool Maximum, bool Offset>
class RefExtreme {
    struct Number {
        double value;
        int bar;
    };
    int length_;
    int bar_ = -1;
    std::deque<Number> numbers_, before_bar_;

    double sample(double src) {
        if (!is_na(src)) {
            numbers_.push_back({src, bar_});
            if (static_cast<int>(numbers_.size()) > length_) numbers_.pop_front();
        }
        if (bar_ < length_ - 1 || numbers_.empty()) return na<double>();
        Number best = numbers_.front();
        for (const Number& number : numbers_) {
            if (Maximum ? number.value >= best.value : number.value <= best.value) best = number;
        }
        return Offset ? best.bar - bar_ : best.value;
    }

public:
    explicit RefExtreme(int length) : length_(length) {}
    double compute(double src) {
        before_bar_ = numbers_;
        ++bar_;
        return sample(src);
    }
    double recompute(double src) {
        if (bar_ < 0) return compute(src);
        numbers_ = before_bar_;
        return sample(src);
    }
};

using RefHighest = RefExtreme<true, false>;
using RefLowest = RefExtreme<false, false>;
using RefHighestBars = RefExtreme<true, true>;
using RefLowestBars = RefExtreme<false, true>;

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

// --- Designed cadence pins, with chart bar addressing ---

static void test_cadence7_pin() {
    std::printf("test_cadence7_pin\n");
    ta::Highest hi(5);
    int call = 0;
    for (int b = 0; b < kNumHighs; ++b) {
        ta::BarContextScope scope(b, 0);
        if (b % 7 != 3) continue;
        double v = hi.compute(synthetic_high(b));
        CHECK(call < 13);
        if (call < 13) CHECK(tv_size(v) == kTvSizesCadence7[call]);
        if (call == 0) CHECK(is_na(v));                 // bar 3 < length - 1 = 4
        if (call == 1) CHECK(near(v, 120.0));            // max{bar 3, bar 10}: 2 executions, not na
        if (call == 5) CHECK(near(v, 170.0));           // bar 31's 170, one call back
        ++call;
    }
    CHECK(call == 13);
    CHECK(!ta::bar_context().installed);   // every scope restored on exit
}

static void test_cadence9_pin() {
    std::printf("test_cadence9_pin\n");
    ta::Highest hi(5);
    int call = 0;
    for (int b = 0; b < kNumHighs; ++b) {
        ta::BarContextScope scope(b, 0);
        if (b % 9 != 3) continue;
        double v = hi.compute(synthetic_high(b));
        CHECK(call < 10);
        if (call < 10) CHECK(tv_size(v) == kTvSizesCadence9[call]);
        // The five calls up to bar 48 start at bar 12; bar 30 holds the high.
        if (call == 5) CHECK(near(v, 165.0));
        ++call;
    }
    CHECK(call == 10);
}

// Evaluate the guard in chart context, including bars that make no call.
// Negating the designed highs preserves the lowest/highest mirror.
static void test_cadence_pin_lowest_mirror() {
    std::printf("test_cadence_pin_lowest_mirror\n");
    for (int cadence : {7, 9}) {
        ta::Highest hi(5);
        ta::Lowest lo(5);
        for (int b = 0; b < kNumHighs; ++b) {
            ta::BarContextScope scope(b, 0);
            if (b % cadence != 3) continue;
            double h = hi.compute(synthetic_high(b));
            double l = lo.compute(-synthetic_high(b));
            CHECK(same(l, is_na(h) ? h : -h));   // lowest(-x) == -highest(x)
        }
    }
}

// --- na iff bar_index < length - 1 (never "until length executions") ---

static void test_na_until_bar_length_minus_1() {
    std::printf("test_na_until_bar_length_minus_1\n");
    // A caller executing on bars 0..3 of a length-5 window: na on every one,
    // then bar 4 answers from the numbers given so far even though bar 4 is
    // only the 2nd execution of the second object below.
    {
        ta::Highest every(5);
        for (int b = 0; b < 4; ++b) {
            ta::BarContextScope scope(b, 0);
            CHECK(is_na(every.compute(1.0 + b)));
        }
        ta::BarContextScope scope(4, 0);
        CHECK(near(every.compute(0.5), 4.0));
    }
    {
        ta::Highest sparse(5);
        { ta::BarContextScope scope(2, 0); CHECK(is_na(sparse.compute(7.0))); }
        { ta::BarContextScope scope(4, 0); CHECK(near(sparse.compute(3.0), 7.0)); }  // max{bar 2, bar 4}
        { ta::BarContextScope scope(5, 0); CHECK(near(sparse.compute(2.0), 7.0)); }  // {7, 3, 2}
        // expectation corrected: 3 -> 7, because all four calls still fit.
        { ta::BarContextScope scope(8, 0); CHECK(near(sparse.compute(1.0), 7.0)); }  // {7, 3, 2, 1}
    }
    // Origin: a feed whose first bar is Pine bar 7 warms up over ITS first
    // `length` bars (identical to the deque), not TV's bar_index rule alone.
    {
        ta::Highest hi(3);
        { ta::BarContextScope scope(7, 7); CHECK(is_na(hi.compute(1.0))); }
        { ta::BarContextScope scope(8, 7); CHECK(is_na(hi.compute(2.0))); }
        { ta::BarContextScope scope(9, 7); CHECK(near(hi.compute(0.5), 2.0)); }
    }
    // length <= 0 stays na forever (compat with the deque's empty window).
    {
        ta::Highest zero(0);
        ta::Lowest neg(-2);
        for (int b = 0; b < 4; ++b) {
            ta::BarContextScope scope(b, 0);
            CHECK(is_na(zero.compute(1.0)));
            CHECK(is_na(neg.compute(1.0)));
        }
    }
}

// --- The *Bars variants: the winner's bar minus the current one ---

static void test_bars_variants_ring() {
    std::printf("test_bars_variants_ring\n");
    // Bar 3's 120 beats bar 10's 110: 3 - 10. Bar 31's peak 170 stays the
    // highest on the calls at 38..59: 31 minus each of them; bar 66's new
    // peak 210 resets the offset to 0. Negation mirrors it.
    // expectation corrected: {-1, -2, -3, -4} -> {-7, -14, -21, -28}, because
    // an offset counts chart bars, skipped ones included.
    static const double kExpect[10] = {0, -7, 0, 0, 0, -7, -14, -21, -28, 0};
    ta::HighestBars hb(5);
    ta::LowestBars lb(5);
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

    // Fresh-window tie rule: on consecutive calls the NEWEST equal extremum wins:
    // measured on TradingView with owned scripts (2026-12-02).
    {
        ta::HighestBars t(4);
        ta::LowestBars u(4);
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
        ta::HighestBars t2(4);
        for (int b = 0; b < 4; ++b) v = t2.compute(xs[b]);
        CHECK(near(v, -1.0));
    }

    // A missing value takes no place, and the offset counts its bar.
    // expectation corrected: -1 -> -3, because {9, 7, 2} are the last three
    // numbers and the 9 is on bar 0.
    {
        ta::HighestBars t(3);
        double v = na<double>();
        double xs[4] = {9.0, na<double>(), 7.0, 2.0};
        for (int b = 0; b < 4; ++b) {
            ta::BarContextScope scope(b, 0);
            v = t.compute(xs[b]);
            if (b == 1) CHECK(is_na(v));
        }
        CHECK(near(v, -3.0));
    }
}

// --- Every-bar callers: byte-identical to the reference, in every mode ---

// mode 0: no context installed (standalone / unit-test cadence)
// mode 1: chart context, bars 0..n-1, origin 0
// mode 2: chart context after a bar_index_offset: bars 1000.., origin 1000
// Every third bar also issues a recompute() with a different value (bar
// magnifier / lookahead partial ticks) before moving on.
template <class Extreme, class Ref>
static void every_bar_identity(int length, int mode, int na_every, unsigned seed) {
    const int n = 257;
    std::vector<double> xs = make_series(n, seed, na_every);
    std::vector<double> ys = make_series(n, seed ^ 0x9e3779b9u, na_every);
    Extreme extreme(length);
    Ref ref(length);
    for (int b = 0; b < n; ++b) {
        long long bar = mode == 2 ? 1000 + b : b;
        long long origin = mode == 2 ? 1000 : 0;
        if (mode == 0) {
            CHECK(same(extreme.compute(xs[b]), ref.compute(xs[b])));
            if (b % 3 == 2) CHECK(same(extreme.recompute(ys[b]), ref.recompute(ys[b])));
        } else {
            ta::BarContextScope scope(bar, origin);
            CHECK(same(extreme.compute(xs[b]), ref.compute(xs[b])));
            if (b % 3 == 2) CHECK(same(extreme.recompute(ys[b]), ref.recompute(ys[b])));
        }
    }
}

static void test_every_bar_identity() {
    std::printf("test_every_bar_identity\n");
    for (int length : {1, 2, 3, 5, 8, 13, 50}) {
        for (int mode = 0; mode < 3; ++mode) {
            // Every seventh value missing, then none.
            for (int na_every : {7, 0}) {
                every_bar_identity<ta::Highest, RefHighest>(length, mode, na_every, 17u + length);
                every_bar_identity<ta::Lowest, RefLowest>(length, mode, na_every, 29u + length);
                every_bar_identity<ta::HighestBars, RefHighestBars>(length, mode, na_every, 7u + length);
                every_bar_identity<ta::LowestBars, RefLowestBars>(length, mode, na_every, 11u + length);
            }
        }
    }
    // recompute() before the first compute() behaves as the first bar (the
    // pristine rule the recompute suite pins), with and without a context.
    {
        ta::Highest a(3);
        RefHighest r(3);
        CHECK(same(a.recompute(2.0), r.recompute(2.0)));
        CHECK(same(a.compute(5.0), r.compute(5.0)));
        CHECK(same(a.compute(1.0), r.compute(1.0)));
        ta::HighestBars hb(2);
        CHECK(is_na(hb.recompute(1.0)));
        ta::BarContextScope scope(0, 0);
        ta::Lowest c(2);
        CHECK(is_na(c.recompute(4.0)));
    }
}

// --- request.security context: its own index, nested inside the chart's ---

// Models the engine's dispatch: the chart scope wraps on_bar with the Pine
// bar_index; each security evaluation is dispatched under the requested
// context's evaluated-bar index (complete: eval_complete_count - 1, partial:
// eval_complete_count). An HTF of ratio 4 with lookahead partial ticks: the
// every-bar HTF caller must equal the deque fed one value per HTF bar, the
// partial recomputes must not advance it, and the chart's own window must be
// unaffected by the nested scope.
static void test_htf_context_sanity() {
    std::printf("test_htf_context_sanity\n");
    const int ratio = 4;
    const int n = 200;
    std::vector<double> chart = make_series(n, 99u, 0);
    ta::Highest chart_hi(5);
    RefHighest chart_ref(5);
    ta::Highest htf_hi(3);
    RefHighest htf_ref(3);
    ta::Highest htf_cond(3);   // conditional HTF caller: executes on even HTF bars only
    long long eval_complete = 0;
    double bucket_high = na<double>();
    int sub = 0;
    for (int b = 0; b < n; ++b) {
        ta::BarContextScope chart_scope(b, 0);
        // --- security feed for this chart bar (engine: before on_bar) ---
        bucket_high = is_na(bucket_high) ? chart[b] : std::fmax(bucket_high, chart[b]);
        ++sub;
        const bool complete = (sub == ratio);
        if (complete) ++eval_complete;
        const long long sec_bar = complete ? eval_complete - 1 : eval_complete;
        {
            ta::BarContextScope sec_scope(sec_bar, 0);
            CHECK(ta::bar_context().bar_index == sec_bar);
            // codegen: compute on the bucket's first tick, recompute after.
            if (sub == 1) {
                htf_hi.compute(bucket_high);
                htf_ref.compute(bucket_high);
            } else {
                double v = htf_hi.recompute(bucket_high);
                CHECK(same(v, htf_ref.recompute(bucket_high)));
            }
            if (complete && (sec_bar % 2 == 0)) {
                double v = htf_cond.recompute(bucket_high);
                // Conditional HTF caller: HTF bar 2 reads the numbers of bars
                // 2 and 0; never na past HTF bar 1.
                if (sec_bar >= 2) CHECK(!is_na(v));
                if (sec_bar == 0) CHECK(is_na(v));
            }
        }
        CHECK(ta::bar_context().installed && ta::bar_context().bar_index == b);
        if (complete) {
            sub = 0;
            bucket_high = na<double>();
        }
        // --- chart on_bar ---
        CHECK(same(chart_hi.compute(chart[b]), chart_ref.compute(chart[b])));
    }
    CHECK(!ta::bar_context().installed);
}

int main() {
    test_cadence7_pin();
    test_cadence9_pin();
    test_cadence_pin_lowest_mirror();
    test_na_until_bar_length_minus_1();
    test_bars_variants_ring();
    test_every_bar_identity();
    test_htf_context_sanity();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
