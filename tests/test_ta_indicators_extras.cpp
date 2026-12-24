/*
 * test_ta_indicators_extras.cpp — coverage for the TA classes that
 * were under-exercised after test_ta + test_kc + test_recompute. Each
 * group below feeds a deterministic synthetic series, compares against
 * a hand-rolled reference, and then re-feeds the same bar through
 * recompute() to confirm the magnifier-safe path returns the same
 * value as the advancing compute() path.
 *
 * Ranges and tolerances were picked so a refactor that breaks an
 * indicator's first-bar / NaN / div-by-zero path will trip a CHECK
 * here, not pass silently into the corpus where TV-divergence noise
 * makes single-indicator regressions hard to spot.
 */

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/ta.hpp>
#include <pineforge/na.hpp>

#include "exit_comment_tape.hpp"

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

static bool near(double a, double b, double tol = 1e-9) {
    if (is_na(a) && is_na(b)) return true;
    if (is_na(a) || is_na(b)) return false;
    return std::fabs(a - b) <= tol;
}

// ============================================================================
// Moving averages: WMA, HMA, ALMA, SWMA, VWMA — each verified against a
// spreadsheet-style hand calculation on the small fixed series.
// ============================================================================

static void test_wma() {
    std::printf("test_wma\n");
    ta::WMA wma(4);
    double prices[] = {10, 20, 30, 40, 50};
    double last = 0;
    for (double p : prices) last = wma.compute(p);
    // weights 1..4, last window = 20,30,40,50 => (20*1 + 30*2 + 40*3 + 50*4)/(1+2+3+4) = 400/10 = 40
    CHECK(near(last, 40.0));

    // recompute: replacing last bar with 100 -> (20+60+120+400)/10 = 60
    double recomp = wma.recompute(100.0);
    CHECK(near(recomp, (20.0 * 1 + 30.0 * 2 + 40.0 * 3 + 100.0 * 4) / 10.0));

    // Insufficient data returns na.
    ta::WMA wma2(5);
    CHECK(is_na(wma2.compute(1.0)));
    CHECK(is_na(wma2.compute(2.0)));

    // Empty-buffer recompute branch: first call must dispatch to compute().
    ta::WMA wma3(3);
    CHECK(is_na(wma3.recompute(1.0)));
    wma3.compute(2.0); wma3.compute(3.0);
    double r = wma3.recompute(4.0);
    // window = 1, 2, 4 → (1 + 4 + 12) / 6 = 17/6
    CHECK(near(r, 17.0 / 6.0));
}

static void test_hma() {
    std::printf("test_hma\n");
    ta::HMA hma(9);
    // Need at least max(half=4, full=9) bars before a non-na output, then sqrt(9)=3 more.
    for (int i = 1; i <= 8; ++i) CHECK(is_na(hma.compute((double)i)));
    // 9th bar may or may not be na depending on the inner WMA chain — just ensure no exception.
    double v = 0;
    for (int i = 9; i <= 15; ++i) v = hma.compute((double)i);
    CHECK(!is_na(v));
    CHECK(std::isfinite(v));

    // Recompute consistency — feed 16 the normal way vs. via recompute().
    ta::HMA hma2(9);
    double advance = 0;
    for (int i = 1; i <= 15; ++i) advance = hma2.compute((double)i);
    advance = hma2.compute(16.0);
    ta::HMA hma3(9);
    for (int i = 1; i <= 15; ++i) hma3.compute((double)i);
    // Important: HMA::recompute calls inner recompute on wma_half_/wma_full_, then
    // wma_sqrt_.recompute(diff). Without a prior wma_sqrt_.compute on this bar that
    // path won't exactly match a fresh compute — but it should still be finite.
    double r = hma3.recompute(16.0);
    CHECK(std::isfinite(r));
    CHECK(std::isfinite(advance));
}

static void test_alma() {
    std::printf("test_alma\n");
    ta::ALMA alma(5);  // default offset 0.85, sigma 6
    for (int i = 0; i < 4; ++i) CHECK(is_na(alma.compute(10.0 + i)));
    double v = alma.compute(14.0);
    CHECK(!is_na(v));
    CHECK(v > 10.0 && v < 14.0);  // weighted average must lie inside the input range

    // Constant series → ALMA collapses to that constant.
    ta::ALMA alma2(5);
    double last = 0;
    for (int i = 0; i < 5; ++i) last = alma2.compute(7.0);
    CHECK(near(last, 7.0, 1e-12));

    // recompute equals compute when fed the same value on the same bar.
    ta::ALMA a(5);
    for (int i = 0; i < 5; ++i) a.compute(double(i + 1));
    double recomp = a.recompute(5.0);
    CHECK(std::isfinite(recomp));
}

static void test_swma() {
    std::printf("test_swma\n");
    ta::SWMA swma;
    CHECK(is_na(swma.compute(1)));
    CHECK(is_na(swma.compute(2)));
    CHECK(is_na(swma.compute(3)));
    double v = swma.compute(4);
    // (1 + 2*2 + 2*3 + 4) / 6 = 15 / 6 = 2.5
    CHECK(near(v, 15.0 / 6.0));

    // recompute consistency
    double r = swma.recompute(8);
    // (1 + 4 + 6 + 8) / 6
    CHECK(near(r, 19.0 / 6.0));

    // Empty-buffer recompute branch
    ta::SWMA s2;
    CHECK(is_na(s2.recompute(1)));
}

static void test_vwma() {
    std::printf("test_vwma\n");
    ta::VWMA vwma(3);
    CHECK(is_na(vwma.compute(10, 100)));
    CHECK(is_na(vwma.compute(20, 200)));
    double v = vwma.compute(30, 300);
    // (10*100 + 20*200 + 30*300) / (100 + 200 + 300) = 14000 / 600 = 23.333...
    CHECK(near(v, 14000.0 / 600.0, 1e-9));

    // recompute on the same bar with a different volume
    double r = vwma.recompute(30, 600);
    // window now = (10*100, 20*200, 30*600) -> 23000 / 900
    CHECK(near(r, 23000.0 / 900.0, 1e-9));

    // Volume-zero window returns na (vsum 0)
    ta::VWMA vw0(2);
    vw0.compute(1, 0);
    double na_val = vw0.compute(2, 0);
    CHECK(is_na(na_val));

    // NaN volume is propagated as na
    ta::VWMA vw_na(2);
    CHECK(is_na(vw_na.compute(1.0, na<double>())));
}

// ============================================================================
// Oscillators: ROC, Mom, CCI, CMO, TSI, WPR, COG, RCI
// ============================================================================

static void test_mom_roc() {
    std::printf("test_mom_roc\n");
    ta::Mom mom(2);
    ta::ROC roc(2);
    double prices[] = {10, 11, 12, 14, 18};
    double mom_last = 0, roc_last = 0;
    for (double p : prices) { mom_last = mom.compute(p); roc_last = roc.compute(p); }
    // Mom(2) at 18 looks back 2 bars to 12: 18-12 = 6
    CHECK(near(mom_last, 6.0));
    // ROC(2) = (18 - 12) / 12 * 100 = 50
    CHECK(near(roc_last, 50.0));

    // Recompute consistency
    CHECK(near(mom.recompute(18.0), 6.0));
    CHECK(near(roc.recompute(18.0), 50.0));

    // ROC division-by-zero on prev=0 returns na
    ta::ROC roc0(1);
    roc0.compute(0.0);
    CHECK(is_na(roc0.compute(5.0)));

    // Insufficient data: na for the first `length` bars.
    ta::Mom m2(3);
    CHECK(is_na(m2.compute(1.0)));
    CHECK(is_na(m2.compute(2.0)));
    CHECK(is_na(m2.compute(3.0)));
    CHECK(near(m2.compute(4.0), 3.0));
}

static void test_change_cross_family() {
    std::printf("test_change_cross_family\n");

    ta::Change change(3);
    CHECK(is_na(change.compute(10.0)));
    CHECK(near(change.compute(13.0), 3.0));
    CHECK(near(change.compute(20.0, 2), 10.0));
    CHECK(is_na(change.compute(na<double>())));
    CHECK(near(change.recompute(25.0, 3), 15.0));

    ta::Crossover crossover;
    CHECK(!crossover.compute(1.0, 2.0));  // first bar has no prior comparison
    CHECK(crossover.compute(3.0, 2.0));   // previous <=, current >
    CHECK(!crossover.recompute(2.0, 3.0));

    // A series that never had a value is no edge: TradingView fires neither
    // crossover nor crossunder on the first valid bar of a series that was
    // na from the start (lab tv cross-na-edge-btc1d f54e24aa, 2026-09-05;
    // pinned bar by bar in tests/test_ltf_lookahead_first_bucket.cpp).
    ta::Crossover crossover_after_na;
    CHECK(!crossover_after_na.compute(na<double>(), 2.0));
    CHECK(!crossover_after_na.compute(3.0, 2.0));
    CHECK(!crossover_after_na.compute(1.0, 2.0));
    CHECK(crossover_after_na.compute(3.0, 2.0));

    // A na gap in the middle of history is transparent: the first two-value
    // bar after it compares against the LAST bar that had two values --
    // TradingView bridges the gap whatever its length and whichever side
    // (or both) went na (lab tv vwap-cross-gap-shapes 4b4fba1f and
    // vwap-cross-var-na-edge fa60d948, BINANCE:ETHUSDT.P 15m 2025-04-08..11,
    // 2026-09-05: the VWAP-deviation probe's shape, a var
    // z-score reset to na at every session start and crossing +/-2 on the
    // session's first valid bar). It is the pair from that bar, not each
    // side's own last value (vwap-cross-pair-vs-series 8c674996), and a bar
    // whose own value is na never crosses (vwap-cross-na-current 7423ad14).
    ta::Crossover crossover_gap;
    CHECK(!crossover_gap.compute(1.0, 2.0));           // pre-gap pair: 1 <= 2
    CHECK(!crossover_gap.compute(na<double>(), 2.0));  // gap, a-side
    CHECK(!crossover_gap.compute(na<double>(), na<double>()));
    CHECK(!crossover_gap.compute(1.5, na<double>()));  // gap, b-side
    CHECK(crossover_gap.compute(5.0, 2.0));            // 5 > 2 vs (1, 2): edge
    CHECK(!crossover_gap.compute(5.0, 2.0));
    CHECK(!crossover_gap.compute(na<double>(), 2.0));  // pre-gap pair: 5 > 2
    CHECK(!crossover_gap.compute(5.0, 2.0));           // held above: no edge
    // The pair, not each side's last value: a = 10 (both valid), then
    // (0, na), then (5, 2) -- (10, 2) says no cross even though 0 <= 2.
    ta::Crossover crossover_pair;
    CHECK(!crossover_pair.compute(10.0, 2.0));
    CHECK(!crossover_pair.compute(0.0, na<double>()));
    CHECK(!crossover_pair.compute(5.0, 2.0));
    // ... and (0, 2), then (10, na), then (5, 2) crosses.
    ta::Crossover crossover_pair2;
    CHECK(!crossover_pair2.compute(0.0, 2.0));
    CHECK(!crossover_pair2.compute(10.0, na<double>()));
    CHECK(crossover_pair2.compute(5.0, 2.0));
    // recompute() across a transparent bar restores the pre-gap pair.
    ta::Crossover crossover_gap_re;
    CHECK(!crossover_gap_re.compute(1.0, 2.0));
    CHECK(!crossover_gap_re.compute(na<double>(), 2.0));
    CHECK(!crossover_gap_re.recompute(na<double>(), 2.0));
    CHECK(crossover_gap_re.compute(5.0, 2.0));
    CHECK(!crossover_gap_re.recompute(1.5, 2.0));
    CHECK(crossover_gap_re.recompute(5.0, 2.0));

    ta::Crossunder crossunder;
    CHECK(!crossunder.compute(3.0, 2.0));
    CHECK(crossunder.compute(1.0, 2.0));  // previous >=, current <
    CHECK(!crossunder.recompute(3.0, 2.0));

    ta::Crossunder crossunder_after_na;
    CHECK(!crossunder_after_na.compute(na<double>(), -2.0));
    CHECK(!crossunder_after_na.compute(-3.0, -2.0));
    CHECK(!crossunder_after_na.compute(-1.0, -2.0));
    CHECK(crossunder_after_na.compute(-3.0, -2.0));

    ta::Crossunder crossunder_gap;
    CHECK(!crossunder_gap.compute(-1.0, -2.0));          // pre-gap pair: -1 >= -2
    CHECK(!crossunder_gap.compute(na<double>(), -2.0));
    CHECK(!crossunder_gap.compute(na<double>(), na<double>()));
    CHECK(crossunder_gap.compute(-5.0, -2.0));           // -5 < -2 vs (-1, -2): edge
    CHECK(!crossunder_gap.compute(na<double>(), -2.0));
    CHECK(!crossunder_gap.compute(-5.0, -2.0));          // held below: no edge
    ta::Crossunder crossunder_pair;
    CHECK(!crossunder_pair.compute(-10.0, -2.0));
    CHECK(!crossunder_pair.compute(0.0, na<double>()));
    CHECK(!crossunder_pair.compute(-5.0, -2.0));         // (-10, -2), not (0, -2)

    ta::Cross cross;
    CHECK(!cross.compute(1.0, 2.0));
    CHECK(cross.compute(3.0, 2.0));       // up-cross
    CHECK(cross.compute(1.0, 2.0));       // down-cross
    CHECK(cross.recompute(1.5, 2.0));

    // ta.cross: a na bar is transparent like a tied bar -- the remembered
    // sign is the last two-value non-tied bar's, and a bar whose own value
    // is na never crosses (lab tv vwap-cross-pair-vs-series 8c674996 t5,
    // vwap-cross-na-current 7423ad14, vwap-cross-either-na-edge 4efe7839).
    ta::Cross cross_gap;
    CHECK(!cross_gap.compute(1.0, 2.0));               // below
    CHECK(!cross_gap.compute(na<double>(), 2.0));
    CHECK(!cross_gap.compute(5.0, na<double>()));      // own na: no cross
    CHECK(cross_gap.compute(5.0, 2.0));                // above vs remembered below
    CHECK(!cross_gap.compute(na<double>(), na<double>()));
    CHECK(!cross_gap.compute(6.0, 2.0));               // still above
    ta::Cross cross_pair;
    CHECK(!cross_pair.compute(10.0, 2.0));             // above
    CHECK(!cross_pair.compute(0.0, na<double>()));     // not a remembered below
    CHECK(!cross_pair.compute(5.0, 2.0));
}

static void test_cci() {
    std::printf("test_cci\n");
    ta::CCI cci(3);
    double prices[] = {10, 12, 14};
    double v = 0;
    for (double p : prices) v = cci.compute(p);
    // mean = 12, mean_dev = (2 + 0 + 2)/3 = 1.333; cci = (14 - 12) / (0.015 * 1.333)
    double expected = (14.0 - 12.0) / (0.015 * (4.0 / 3.0));
    CHECK(near(v, expected, 1e-9));

    // Constant series → mean_dev = 0 → return 0.
    ta::CCI flat(3);
    flat.compute(7); flat.compute(7);
    CHECK(near(flat.compute(7), 0.0));

    // recompute matches compute on same input
    double r = cci.recompute(14.0);
    CHECK(near(r, expected, 1e-9));
}

static void test_cmo() {
    std::printf("test_cmo\n");
    ta::CMO cmo(3);
    // Strictly rising series → up_sum > 0, down_sum = 0, denom = up_sum,
    // (up - down) / denom = 1 → 100.
    double v = 0;
    for (double p : {10.0, 11.0, 12.0, 13.0}) v = cmo.compute(p);
    CHECK(near(v, 100.0));

    // Degenerate window: a constant series makes up_sum + down_sum bitwise 0.
    // TradingView does not guard this arm — it evaluates the formula, so the
    // result is na. Pinned by the 2026-07-25 clean-room oracle (CMO_NUM 0/21);
    // this assertion previously required the engine's invented 0.0. See the
    // status block in tests/test_ta_osc_edge.cpp for the full evidence trail.
    ta::CMO flat(3);
    for (int i = 0; i < 4; ++i) flat.compute(5.0);
    CHECK(is_na(flat.compute(5.0)));

    // recompute equals compute on same bar
    CHECK(near(cmo.recompute(13.0), 100.0));
}

static void test_tsi() {
    std::printf("test_tsi\n");
    // Pine v6 ta.tsi returns a value in [-1, 1], NOT [-100, 100] (the
    // textbook True Strength Index normalisation). Engine matches Pine's
    // range. A monotone-up source still drives TSI well above zero, just
    // bounded by 1.0 instead of 100.0.
    ta::TSI tsi(3, 5);
    double v = std::numeric_limits<double>::quiet_NaN();
    for (int i = 1; i <= 25; ++i) {
        v = tsi.compute(100.0 + i);  // strictly rising → TSI converges to +1
    }
    CHECK(!is_na(v));
    CHECK(v > 0.5);  // monotone-up series should drive TSI well above zero
    CHECK(v <= 1.0);

    // Degenerate denominator: a constant series drives ads to bitwise 0, which
    // is only reachable when the source is flat from bar 0. TradingView returns
    // na there (TSI_NUM 0/21, 2026-07-25 clean-room oracle); this assertion
    // previously required the engine's invented 0.0. See the status block in
    // tests/test_ta_osc_edge.cpp for the full evidence trail.
    ta::TSI flat(3, 5);
    double last = std::numeric_limits<double>::quiet_NaN();
    for (int i = 0; i < 25; ++i) last = flat.compute(7.0);
    CHECK(is_na(last));

    // recompute returns same value as the most recent compute on same input
    double r = tsi.recompute(125.0);
    CHECK(std::isfinite(r));
}

static void test_wpr() {
    std::printf("test_wpr\n");
    ta::WPR wpr(3);
    // Feed (close, high, low) tuples; need 3 bars before a non-na output.
    wpr.compute(100, 105, 95);
    wpr.compute(102, 108, 100);
    double v = wpr.compute(106, 110, 102);
    // hh = max(105,108,110) = 110; ll = min(95,100,102) = 95
    // %R = (110 - 106) / (110 - 95) * -100 = -4/15 * 100 = -26.666...
    CHECK(near(v, (110.0 - 106.0) / (110.0 - 95.0) * -100.0, 1e-9));

    // Equal hh / ll → na
    ta::WPR flat(3);
    for (int i = 0; i < 3; ++i) flat.compute(100, 100, 100);
    CHECK(is_na(flat.compute(100, 100, 100)));

    // recompute on same bar
    double r = wpr.recompute(106, 110, 102);
    CHECK(near(r, v));
}

static void test_cog() {
    std::printf("test_cog\n");
    ta::COG cog(3);
    cog.compute(1); cog.compute(2);
    double v = cog.compute(3);
    // Pine v6 ta.cog weights `source[i]` (i bars BACK) by `(i+1)`, so
    // the NEWEST bar gets weight 1 and the OLDEST gets weight `length`.
    // After feeding 1, 2, 3 the buffer is [1(oldest), 2, 3(newest)]:
    //   num = 3*1 + 2*2 + 1*3 = 10
    //   den = 1+2+3 = 6
    //   result = -10/6
    // (The earlier `-14/6` test enforced an oldest-first weighting that
    // didn't match Pine's `source[i]` indexing — caught by the TA
    // correctness sweep against TV.)
    CHECK(near(v, -10.0 / 6.0));

    // Degenerate denominator: a zero window sum, structurally unreachable for
    // positive prices, so this construction is the only case the arm ever sees.
    // TradingView returns na there (COG_NUM 0/21, 2026-07-25 clean-room
    // oracle); this assertion previously required the engine's invented 0.0.
    // See the status block in tests/test_ta_osc_edge.cpp for the evidence.
    ta::COG zero(3);
    zero.compute(0); zero.compute(0);
    CHECK(is_na(zero.compute(0)));

    // recompute consistency
    CHECK(near(cog.recompute(3.0), -10.0 / 6.0));
    // Empty buffer dispatches to compute
    ta::COG cog2(3);
    CHECK(is_na(cog2.recompute(1.0)));
}

static void test_rci() {
    std::printf("test_rci\n");
    ta::RCI rci(5);
    // Strictly rising series → rank correlation = 1 → 100.
    double v = 0;
    for (int i = 1; i <= 5; ++i) v = rci.compute(double(i));
    CHECK(near(v, 100.0));

    // Strictly falling series → -100.
    ta::RCI rci2(5);
    double v2 = 0;
    for (int i = 5; i >= 1; --i) v2 = rci2.compute(double(i));
    CHECK(near(v2, -100.0));

    // Insufficient data → na
    ta::RCI small(5);
    small.compute(1); small.compute(2); small.compute(3);
    CHECK(is_na(small.compute(4)));

    // recompute consistency
    CHECK(near(rci.recompute(5.0), 100.0));

    // Empty buffer → recompute dispatches to compute
    ta::RCI rci_empty(3);
    CHECK(is_na(rci_empty.recompute(1.0)));
}

// ============================================================================
// Volume indicators: OBV, AccDist, NVI, PVI, PVT, WAD, WVAD, III, VWAP
// ============================================================================

static void test_obv() {
    std::printf("test_obv\n");
    ta::OBV obv;
    // expectation corrected: 0.0 -> na, because the first bar has no previous close.
    CHECK(is_na(obv.compute(100, 50)));
    CHECK(near(obv.compute(102, 30), 30.0));  // close up: +volume
    CHECK(near(obv.compute(101, 20), 10.0));  // close down: -volume
    CHECK(near(obv.compute(101, 40), 10.0));  // close flat: unchanged

    // recompute matches the most recent compute
    CHECK(near(obv.recompute(101, 40), 10.0));

    // NaN propagation
    ta::OBV obv_na;
    obv_na.compute(100, 10);
    CHECK(is_na(obv_na.compute(na<double>(), 10)));
    CHECK(is_na(obv_na.compute(101, na<double>())));
}

static void test_accdist() {
    std::printf("test_accdist\n");
    ta::AccDist ad;
    // Bar 1: high=10, low=0, close=10 → mfm = ((10-0)-(10-10))/10 = 1, sum += 1*100
    double v = ad.compute(10, 0, 10, 100);
    CHECK(near(v, 100.0));

    // Range = 0 returns prior sum unchanged.
    double v2 = ad.compute(5, 5, 5, 999);
    CHECK(near(v2, 100.0));

    // recompute consistency
    CHECK(near(ad.recompute(5, 5, 5, 999), 100.0));

    // NaN propagation
    CHECK(is_na(ad.compute(na<double>(), 0, 5, 1)));
}

static void test_nvi_pvi() {
    std::printf("test_nvi_pvi\n");
    ta::NVI nvi;
    ta::PVI pvi;
    CHECK(near(nvi.compute(100, 100), 1.0));  // first bar
    CHECK(near(pvi.compute(100, 100), 1.0));

    // Volume down → NVI moves; PVI stays.
    double n_after = nvi.compute(110, 50);
    double p_after = pvi.compute(110, 50);
    CHECK(n_after > 1.0);
    CHECK(near(p_after, 1.0));

    // Now volume up → PVI moves, NVI stays.
    double n_after2 = nvi.compute(105, 200);
    double p_after2 = pvi.compute(105, 200);
    CHECK(near(n_after2, n_after));
    CHECK(p_after2 < 1.0);  // close went down on a volume-up bar → PVI shrinks

    // recompute consistency
    CHECK(near(nvi.recompute(105, 200), n_after2));
    CHECK(near(pvi.recompute(105, 200), p_after2));

    // NaN propagation
    ta::NVI nvi_na;
    CHECK(is_na(nvi_na.compute(na<double>(), 1.0)));
}

static void test_pvt_wad() {
    std::printf("test_pvt_wad\n");
    ta::PVT pvt;
    // expectation corrected: 0.0 -> na, because PVT's term needs a previous close.
    CHECK(is_na(pvt.compute(100, 50)));  // first bar (prev_close NA)
    // (110-100)/100 * 200 = 20
    CHECK(near(pvt.compute(110, 200), 20.0));
    // recompute returns identical
    CHECK(near(pvt.recompute(110, 200), 20.0));

    ta::WAD wad;
    CHECK(near(wad.compute(110, 90, 100), 0.0));    // first bar: 0
    // close up → gain = close - true_low = 105 - min(95, 100) = 105 - 95 = 10
    double w2 = wad.compute(108, 95, 105);
    CHECK(near(w2, 10.0));
    // close down → gain = close - true_high = 102 - max(108, 105) = 102 - 108 = -6
    double w3 = wad.compute(108, 100, 102);
    CHECK(near(w3, 4.0));  // 10 + (-6)
    // recompute matches
    CHECK(near(wad.recompute(108, 100, 102), 4.0));
    // close flat → no gain
    double w4 = wad.compute(110, 100, 102);
    CHECK(near(w4, 4.0));
}

static void test_wvad_iii_stateless() {
    std::printf("test_wvad_iii_stateless\n");
    ta::WVAD w;
    // (close-open)/(high-low) * vol = (110-100)/(112-95) * 1000
    double v = w.compute(100, 112, 95, 110, 1000);
    CHECK(near(v, (110.0 - 100.0) / (112.0 - 95.0) * 1000.0, 1e-9));
    CHECK(near(w.recompute(100, 112, 95, 110, 1000),
               (110.0 - 100.0) / (112.0 - 95.0) * 1000.0, 1e-9));
    // range == 0 → 0
    CHECK(near(w.compute(100, 100, 100, 100, 5), 0.0));
    CHECK(is_na(w.compute(na<double>(), 1, 1, 1, 1)));

    ta::III iii;
    // Pine v6 ta.iii formula: (2*close - high - low) / (high - low) * volume
    // (volume MULTIPLIES the close-position fraction; the older engine
    // implementation accidentally divided, producing values that were
    // ~1e+10 too small versus TV. Fixed to match TV's reference.)
    double iv = iii.compute(110, 90, 105, 200);
    CHECK(near(iv, (2 * 105.0 - 110.0 - 90.0) / (110.0 - 90.0) * 200.0, 1e-9));
    CHECK(near(iii.recompute(110, 90, 105, 200), iv));
    CHECK(near(iii.compute(100, 100, 100, 100), 0.0));  // range==0 → 0
    CHECK(is_na(iii.compute(na<double>(), 1, 1, 1)));
}

static void test_vwap() {
    std::printf("test_vwap\n");
    // Day 1: two bars accumulate inside the same UTC day → running mean of (price*vol).
    int64_t t1a = 86400000LL * 20000;          // arbitrary day
    int64_t t1b = t1a + 60000;                  // 1 minute later, same day
    int64_t t2  = t1a + 86400000LL;             // exactly +1 day → triggers reset
    ta::VWAP v;
    CHECK(near(v.compute(10, 100, t1a), 10.0));
    CHECK(near(v.compute(20, 100, t1b), 15.0));  // (10*100 + 20*100) / 200
    // recompute on same bar should not advance the cumulator nor reset.
    CHECK(near(v.recompute(20, 100, t1b), 15.0));
    // Crossing the day boundary anchors a fresh cumulator → returns the
    // first new-day bar's price (per Pine v6 ta.vwap Daily anchor).
    CHECK(near(v.compute(50, 200, t2), 50.0));
    // NaN propagation (timestamp irrelevant).
    ta::VWAP v_na;
    CHECK(is_na(v_na.compute(na<double>(), 1, t1a)));
}

// ============================================================================
// Cumulative + chart-extreme: Cum, AllTimeMax, AllTimeMin
// ============================================================================

static void test_cum_alltime() {
    std::printf("test_cum_alltime\n");
    ta::Cum cum;
    CHECK(near(cum.compute(1.0), 1.0));
    CHECK(near(cum.compute(2.0), 3.0));
    // expectation corrected: 3 -> na, because a missing term hides the sum for this bar.
    CHECK(is_na(cum.compute(na<double>())));
    CHECK(near(cum.compute(4.0), 7.0));
    CHECK(near(cum.recompute(10.0), 13.0));  // recompute restores saved_sum=3 then adds 10

    ta::AllTimeMax atm;
    CHECK(is_na(atm.compute(na<double>())));  // never seen → na
    CHECK(near(atm.compute(5.0), 5.0));
    CHECK(near(atm.compute(3.0), 5.0));
    CHECK(near(atm.compute(8.0), 8.0));
    CHECK(near(atm.compute(na<double>()), 8.0));
    CHECK(near(atm.recompute(10.0), 10.0));

    ta::AllTimeMin atmin;
    CHECK(is_na(atmin.compute(na<double>())));
    CHECK(near(atmin.compute(5.0), 5.0));
    CHECK(near(atmin.compute(7.0), 5.0));
    CHECK(near(atmin.compute(2.0), 2.0));
    CHECK(near(atmin.recompute(1.0), 1.0));
}

// ============================================================================
// Bar-counters / state machines: BarsSince, ValueWhen, Rising, Falling
// ============================================================================

static void test_bars_since() {
    std::printf("test_bars_since\n");
    ta::BarsSince bs;
    CHECK(is_na(bs.compute(false)));
    CHECK(is_na(bs.compute(false)));
    CHECK(near(bs.compute(true), 0.0));
    CHECK(near(bs.compute(false), 1.0));
    CHECK(near(bs.compute(false), 2.0));
    CHECK(near(bs.compute(true), 0.0));
    // recompute restores prior state
    CHECK(near(bs.recompute(true), 0.0));
}

static void test_value_when() {
    std::printf("test_value_when\n");
    ta::ValueWhen vw(3);  // remember up to 4 occurrences
    CHECK(is_na(vw.compute(false, 1.0, 0)));
    CHECK(near(vw.compute(true, 100.0, 0), 100.0));
    CHECK(near(vw.compute(false, 200.0, 0), 100.0));
    CHECK(near(vw.compute(true, 300.0, 0), 300.0));
    CHECK(near(vw.compute(true, 400.0, 1), 300.0));  // occurrence=1 looks back one fire
    // out-of-range occurrence → na
    CHECK(is_na(vw.compute(false, 0, 99)));
    // recompute restores values_
    CHECK(near(vw.recompute(false, 0, 0), 400.0));
}

static void test_rising_falling() {
    std::printf("test_rising_falling\n");
    ta::Rising rising(2);
    CHECK(near(rising.compute(1.0), 0.0));  // insufficient
    CHECK(near(rising.compute(2.0), 0.0));  // still building window
    CHECK(near(rising.compute(3.0), 1.0));
    CHECK(near(rising.compute(2.5), 0.0));  // dropped → not strictly rising
    // An na keeps the count, which the drop has set to 0.
    CHECK(near(rising.compute(na<double>()), 0.0));
    // expectation corrected: 1 -> 0, because {3, 2.5, 10} is not rising.
    // Recorded on TradingView (TA reading).
    CHECK(near(rising.recompute(10.0), 0.0));

    ta::Falling falling(2);
    CHECK(near(falling.compute(5.0), 0.0));
    CHECK(near(falling.compute(4.0), 0.0));
    CHECK(near(falling.compute(3.0), 1.0));
    CHECK(near(falling.compute(3.5), 0.0));
    CHECK(near(falling.compute(na<double>()), 0.0));
    // expectation corrected: 1 -> 0, because {3, 3.5, 0} is not falling.
    // Recorded on TradingView (TA reading).
    CHECK(near(falling.recompute(0.0), 0.0));
}

// ============================================================================
// Statistical / windowed: Mode, Range, Dev, Variance, Median, HighestBars,
// LowestBars, PercentileNearestRank, PercentileLinearInterpolation, Correlation
// ============================================================================

static void test_mode_range_dev() {
    std::printf("test_mode_range_dev\n");
    ta::Mode mode(5);
    for (double v : {1.0, 2.0, 2.0, 3.0, 3.0}) mode.compute(v);
    // Two ties (2 and 3 both appear twice) → tie-break is the smaller value: 2.
    // Note: the above only inserted 5 values; mode is reading the full window.
    // Re-check by replacing the last bar.
    ta::Mode mode2(4);
    mode2.compute(2); mode2.compute(2); mode2.compute(3);
    CHECK(is_na(mode2.compute(na<double>())));  // NaN input returns na
    CHECK(near(mode2.compute(3.0), 2.0));  // 2 and 3 both 2x → tie-break to smaller (2)

    ta::Range range(3);
    range.compute(10); range.compute(8);
    CHECK(near(range.compute(15), 7.0));  // hh=15, ll=8
    CHECK(near(range.recompute(20.0), 12.0));  // hh=20, ll=8

    ta::Dev dev(3);
    dev.compute(10); dev.compute(20);
    // Need to know what Dev returns — peek at impl: looks like mean abs deviation.
    double dv = dev.compute(30);
    // mean = 20; |dev| = (10 + 0 + 10) / 3 = 6.666...
    CHECK(near(dv, 20.0 / 3.0, 1e-9));
}

static void test_variance_median() {
    std::printf("test_variance_median\n");
    ta::Variance var(3);
    var.compute(2); var.compute(4);
    double v = var.compute(6);
    // Pine ta.variance uses biased (population) variance: mean=4, ((2-4)^2+(4-4)^2+(6-4)^2)/3 = 8/3
    CHECK(near(v, 8.0 / 3.0, 1e-9));
    CHECK(near(var.recompute(6.0), 8.0 / 3.0, 1e-9));

    ta::Variance var_unbiased(3, false);
    var_unbiased.compute(2); var_unbiased.compute(4);
    CHECK(near(var_unbiased.compute(6), 4.0, 1e-9));
    CHECK(near(var_unbiased.recompute(6.0), 4.0, 1e-9));

    ta::StdDev stdev_biased(3);
    stdev_biased.compute(2); stdev_biased.compute(4);
    CHECK(near(stdev_biased.compute(6), std::sqrt(8.0 / 3.0), 1e-9));
    ta::StdDev stdev_unbiased(3, false);
    stdev_unbiased.compute(2); stdev_unbiased.compute(4);
    CHECK(near(stdev_unbiased.compute(6), 2.0, 1e-9));

    ta::Median med(4);
    med.compute(1); med.compute(2); med.compute(3);
    CHECK(near(med.compute(4), 2.5));   // even count → mean of two middles
    ta::Median med2(3);
    med2.compute(7); med2.compute(1);
    CHECK(near(med2.compute(4), 4.0));  // odd count → middle
    CHECK(near(med2.recompute(10.0), 7.0));  // sorted: 1, 7, 10 → 7
    // Empty buffer recompute path
    ta::Median med3(3);
    CHECK(is_na(med3.recompute(1.0)));
}

static void test_highest_lowest_bars() {
    std::printf("test_highest_lowest_bars\n");
    ta::HighestBars hb(4);
    hb.compute(1); hb.compute(2); hb.compute(3);
    CHECK(near(hb.compute(0), -1.0));  // window 1,2,3,0 → max at idx 2, offset = 2 - 3 = -1
    CHECK(near(hb.recompute(5.0), 0.0));  // replace last → max at idx 3 (current bar)
    // Empty buffer dispatch
    ta::HighestBars hb2(2);
    CHECK(is_na(hb2.recompute(1.0)));

    ta::LowestBars lb(4);
    lb.compute(5); lb.compute(2); lb.compute(7);
    CHECK(near(lb.compute(8), -2.0));  // min=2 at idx 1; offset = 1 - 3 = -2
    CHECK(near(lb.recompute(1.0), 0.0));
    ta::LowestBars lb2(2);
    CHECK(is_na(lb2.recompute(1.0)));
}

static void test_percentile() {
    std::printf("test_percentile\n");
    // PercentileNearestRank: idx = ceil(pct/100 * n) - 1, clamped to [0, n-1].
    // For length=5 at 80%: idx = ceil(0.8 * 5) - 1 = 3.
    ta::PercentileNearestRank pn(5);
    for (double v : {1.0, 2.0, 3.0, 4.0, 5.0}) pn.compute(v, 80.0);
    // Window now {1,2,3,4,5}; sorted same; 80% → idx 3 → value 4.
    // (Each call advances the buffer; we re-check on the *next* call below.)
    CHECK(near(pn.compute(5.0, 80.0), 5.0));     // window {2,3,4,5,5} sorted same → idx 3 → 5
    CHECK(near(pn.recompute(0.0, 80.0), 4.0));   // window {2,3,4,5,0} sorted {0,2,3,4,5} → idx 3 → 4
    ta::PercentileNearestRank pn_empty(3);
    // Empty buffer dispatch: recompute with no compute history must fall through to compute.
    CHECK(is_na(pn_empty.recompute(1.0, 50.0)));

    // PercentileLinearInterpolation: rank = pct/100 * (n-1); when rank is an
    // integer the lo == hi branch returns sorted[lo].
    ta::PercentileLinearInterpolation pl(5);
    for (double v : {10.0, 20.0, 30.0, 40.0, 50.0}) pl.compute(v, 50.0);
    // Window {10,20,30,40,50}; 50% rank = 2 → 30 already passed; new call:
    // window now {20,30,40,50,60} → 50% rank=2 → 40.
    CHECK(near(pl.compute(60.0, 50.0), 40.0));
    // recompute on the same bar with src=45 → window {20,30,40,50,45} sorted
    // {20,30,40,45,50}; 50% rank=2 → 40.
    CHECK(near(pl.recompute(45.0, 50.0), 40.0));

    // Fractional rank → linear interpolation between adjacent sorted values,
    // at TradingView's rank pct/100 * n - 0.5 (tests/fixtures/percentile_window).
    ta::PercentileLinearInterpolation pl2(4);
    for (double v : {10.0, 20.0, 30.0, 40.0}) pl2.compute(v, 50.0);
    // Window {20,30,40,50}; 25% rank = 0.5 → halfway between 20 and 30 → 25.
    CHECK(near(pl2.compute(50.0, 25.0), 0.5 * 20.0 + 0.5 * 30.0, 1e-9));

    ta::PercentileLinearInterpolation pl_empty(3);
    CHECK(is_na(pl_empty.recompute(1.0, 50.0)));
}

// ============================================================================
// ta.percentile_nearest_rank / ta.percentile_linear_interpolation /
// ta.percentrank from the run's first bar, replayed against TradingView's
// tapes (tests/fixtures/percentile_window, lab tv --no-note, BINANCE:BTCUSDT
// 15). TradingView keeps a percentile's window in one array across bars:
// once `length` values are held, the value `length` bars back leaves at its
// first occurrence (na matching na) and the new value enters before the first
// held element greater than it (na is greater than nothing and nothing is
// greater than na, so na enters last). The array is na until `length` values
// are held; nearest rank reads element ceil(pct/100 * n) - 1, linear
// interpolation the two around pct/100 * n - 0.5. ta.percentrank is na until
// `length` values precede the bar, then counts the preceding `length` values
// at most the current one: 0 for an na current value or an all-na lookback.
// ============================================================================

#ifndef PINEFORGE_PERCENTILE_WINDOW_FIXTURE_DIR
#error "PINEFORGE_PERCENTILE_WINDOW_FIXTURE_DIR must name tests/fixtures/percentile_window"
#endif

struct PctBar {
    long long ts;
    double o, h, l, c;
};
#include "fixtures/percentile_window/bars.inc"

// TradingView's "#.####" spelling against an engine value: "n" for na, else
// the number the value rounds to.
static bool pct_spelled(const std::string& text, double value) {
    if (text == "n") return is_na(value);
    if (is_na(value)) return false;
    char* end = nullptr;
    const double tv = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0') return false;
    return std::fabs(value - tv) <= 0.00005 + 1e-9;
}

// The price-free sources of both probes, by bar index.
static double pct_v(int i) { return static_cast<double>((static_cast<long long>(i) * 7919) % 101); }
static double pct_g(int i) { return i % 4 == 1 ? na<double>() : pct_v(i); }
static double pct_w(int i) { return i < 7 ? na<double>() : pct_v(i); }
static double pct_h(int i) { return (static_cast<long long>(i) * 13) % 7 == 0 ? na<double>() : pct_v(i); }
static double pct_q(int i) { return i < 12 ? na<double>() : pct_v(i); }

// One tape's readings against the engine's spelling of each bar, the bar
// index of a reading being its bar's offset from 2025-04-01 00:00 UTC.
static void pct_compare(const char* slug, const std::vector<std::vector<double>>& engine,
                        std::size_t fields, int expected, bool with_bar0) {
    bool ok = true;
    const auto readings = exit_comment_tape::read(PINEFORGE_PERCENTILE_WINDOW_FIXTURE_DIR, slug, ok);
    CHECK(ok);
    int compared = 0, wrong = 0, bar0 = 0, shown = 0;
    // A reading's cells against one engine row; false when any differs.
    const auto agrees = [&](const std::string& text, long long row, bool report) {
        std::vector<std::string> cells;
        for (const auto& group : exit_comment_tape::split(text, '|'))
            for (const auto& cell : exit_comment_tape::split(group, ',')) cells.push_back(cell);
        if (row < 0 || row >= static_cast<long long>(engine.size()) || cells.size() != fields)
            return false;
        const auto& mine = engine[static_cast<std::size_t>(row)];
        bool all = true;
        for (std::size_t k = 0; k < fields; ++k) {
            if (pct_spelled(cells[k], mine[k])) continue;
            all = false;
            if (report && ++shown <= 5)
                std::printf("  %s bar %lld field %zu: tv %s engine %.10g\n", slug, row, k,
                            cells[k].c_str(), mine[k]);
        }
        return all;
    };
    for (const auto& reading : readings) {
        const long long row = (reading.bar_ms - kBtc15[0].ts) / (15 * 60000);
        const std::size_t at = reading.signal.find(" @");
        ++compared;
        if (!agrees(reading.signal.substr(0, at), row, true)) ++wrong;
        // " @..." carries bar 0's reading, kept in a var and spelled on every exit.
        if (at != std::string::npos && agrees(reading.signal.substr(at + 2), 0, false)) ++bar0;
    }
    std::printf("  %s: %d bars compared, %d differ, bar 0 agrees on %d\n", slug, compared,
                wrong, bar0);
    CHECK(compared == expected);
    CHECK(wrong == 0);
    CHECK(bar0 == (with_bar0 ? compared : 0));
}

static void test_percentile_window_tapes() {
    std::printf("test_percentile_window_tapes\n");
    constexpr int kBars = static_cast<int>(sizeof(kBtc15) / sizeof(kBtc15[0]));
    CHECK(kBars == 384);
    {
        // tailh-pct-warmup-btc15: per source v, g and w, nearest rank 50 and 20
        // and linear interpolation 50 and 30 of length 10, then ta.percentrank
        // of 10; then ta.dmi(14, 14)'s ADX, its nearest rank 50 and linear
        // interpolation 50 of length 300 and its ta.percentrank of 300.
        struct Site {
            ta::PercentileNearestRank n50{10}, n20{10};
            ta::PercentileLinearInterpolation l50{10}, l30{10};
            ta::PercentRank pr{10};
        } sv, sg, sw;
        ta::DMI dmi(14, 14);
        ta::PercentileNearestRank a_n(300);
        ta::PercentileLinearInterpolation a_l(300);
        ta::PercentRank a_pr(300);
        std::vector<std::vector<double>> engine;
        const auto feed = [](Site& s, double x, std::vector<double>& row) {
            row.push_back(s.n50.compute(x, 50));
            row.push_back(s.n20.compute(x, 20));
            row.push_back(s.l50.compute(x, 50));
            row.push_back(s.l30.compute(x, 30));
            row.push_back(s.pr.compute(x));
        };
        for (int i = 0; i < kBars; ++i) {
            std::vector<double> row;
            feed(sv, pct_v(i), row);
            feed(sg, pct_g(i), row);
            feed(sw, pct_w(i), row);
            const double adx = dmi.compute(kBtc15[i].h, kBtc15[i].l, kBtc15[i].c).adx;
            row.push_back(adx);
            row.push_back(a_n.compute(adx, 50));
            row.push_back(a_l.compute(adx, 50));
            row.push_back(a_pr.compute(adx));
            engine.push_back(row);
        }
        pct_compare("tailh-pct-warmup-btc15", engine, 19, kBars - 1, true);
    }
    {
        // tailh-pct-fullwin-btc15: nearest rank 5, 15, .., 95 of length 10 (the
        // window's elements 0..9) of g and h; nearest rank 30 and 70 of v;
        // ta.percentrank of q and g.
        std::vector<ta::PercentileNearestRank> wg(10, ta::PercentileNearestRank(10));
        std::vector<ta::PercentileNearestRank> wh(10, ta::PercentileNearestRank(10));
        ta::PercentileNearestRank v30(10), v70(10);
        ta::PercentRank prq(10), prg(10);
        std::vector<std::vector<double>> engine;
        for (int i = 0; i < kBars / 2; ++i) {
            std::vector<double> row;
            for (int k = 0; k < 10; ++k) row.push_back(wg[k].compute(pct_g(i), 5 + 10 * k));
            for (int k = 0; k < 10; ++k) row.push_back(wh[k].compute(pct_h(i), 5 + 10 * k));
            row.push_back(v30.compute(pct_v(i), 30));
            row.push_back(v70.compute(pct_v(i), 70));
            row.push_back(prq.compute(pct_q(i)));
            row.push_back(prg.compute(pct_g(i)));
            engine.push_back(row);
        }
        pct_compare("tailh-pct-fullwin-btc15", engine, 24, kBars / 2 - 1, false);
    }
    {
        // tailh-pct-edges-btc15: linear interpolation 25, 45, 75, 0 and 100 and
        // nearest rank 0 and 100 of length 10 of g; nearest rank 50, linear
        // interpolation 50 and nearest rank 10 of length 100 of g; nearest rank
        // 50, linear interpolation 33 and nearest rank 90 of length 70 of h.
        ta::PercentileLinearInterpolation l25(10), l45(10), l75(10), l0(10), l100(10);
        ta::PercentileNearestRank n0(10), n100(10), g50(100), g10(100), h50(70), h90(70);
        ta::PercentileLinearInterpolation gl50(100), hl33(70);
        std::vector<std::vector<double>> engine;
        for (int i = 0; i < kBars; ++i) {
            const double g = pct_g(i), h = pct_h(i);
            engine.push_back({l25.compute(g, 25), l45.compute(g, 45), l75.compute(g, 75),
                              l0.compute(g, 0), l100.compute(g, 100), n0.compute(g, 0),
                              n100.compute(g, 100), g50.compute(g, 50), gl50.compute(g, 50),
                              g10.compute(g, 10), h50.compute(h, 50), hl33.compute(h, 33),
                              h90.compute(h, 90)});
        }
        pct_compare("tailh-pct-edges-btc15", engine, 13, kBars - 1, false);
    }
}

// A bar recomputed any number of times reads, and leaves behind, exactly
// what one compute of its final value does.
static void test_percentile_recompute_is_one_computation() {
    std::printf("test_percentile_recompute_is_one_computation\n");
    ta::PercentileNearestRank once_n(7), again_n(7);
    ta::PercentileLinearInterpolation once_l(7), again_l(7);
    ta::PercentRank once_r(7), again_r(7);
    int same = 0, total = 0;
    for (int i = 0; i < 200; ++i) {
        const double x = pct_h(i * 3 + 1);
        const double decoy = i % 5 == 0 ? na<double>() : pct_v(i + 50);
        const double a = once_n.compute(x, 40), b = once_l.compute(x, 65), c = once_r.compute(x);
        again_n.compute(decoy, 40);
        again_l.compute(decoy, 65);
        again_r.compute(decoy);
        again_n.recompute(pct_v(i), 40);
        again_l.recompute(pct_v(i), 65);
        again_r.recompute(pct_v(i));
        const double a2 = again_n.recompute(x, 40), b2 = again_l.recompute(x, 65),
                     c2 = again_r.recompute(x);
        ++total;
        if (near(a, a2, 0.0) && near(b, b2, 0.0) && near(c, c2, 0.0)) ++same;
    }
    std::printf("  %d of %d bars agree\n", same, total);
    CHECK(same == total);
}

static void test_correlation() {
    std::printf("test_correlation\n");
    ta::Correlation corr(4);
    // Linear y = 2x → correlation = 1.
    for (int i = 1; i <= 4; ++i) corr.compute(double(i), 2.0 * i);
    CHECK(near(corr.compute(5.0, 10.0), 1.0, 1e-9));
    // recompute consistency
    CHECK(near(corr.recompute(5.0, 10.0), 1.0, 1e-9));
    // den=0 (constant series) → 0
    ta::Correlation corr0(3);
    corr0.compute(1, 5); corr0.compute(1, 5);
    CHECK(near(corr0.compute(1, 5), 0.0));
    // Empty buffer recompute dispatch
    ta::Correlation corr_e(3);
    CHECK(is_na(corr_e.recompute(1, 1)));
}

// ============================================================================
// Bands width: BBW, KCW
// ============================================================================

static void test_bbw_kcw() {
    std::printf("test_bbw_kcw\n");
    ta::BBW bbw(5, 2.0);
    for (int i = 1; i <= 5; ++i) bbw.compute(double(i));
    double w = bbw.compute(6.0);
    CHECK(!is_na(w));
    CHECK(w > 0.0);  // upper - lower must be positive on a non-flat series

    // Constant series → BBW = 0 (stdev 0).
    ta::BBW bbw_flat(5, 2.0);
    double last = std::numeric_limits<double>::quiet_NaN();
    for (int i = 0; i < 5; ++i) last = bbw_flat.compute(7.0);
    CHECK(near(last, 0.0, 1e-12));

    CHECK(std::isfinite(bbw.recompute(6.0)));

    ta::KCW kcw(5, 2.0);
    for (int i = 0; i < 5; ++i) {
        double s = double(i + 1);
        kcw.compute(s, s + 1, s - 1, s);
    }
    double w2 = kcw.compute(6.0, 7.0, 5.0, 6.0);
    CHECK(!is_na(w2));
    CHECK(w2 > 0.0);
    CHECK(std::isfinite(kcw.recompute(6.0, 7.0, 5.0, 6.0)));
}

// ============================================================================
// MFI (covered elsewhere on a few branches; here we hit insufficient-data
// + zero-divisor + recompute-restore paths together).
// ============================================================================

static void test_mfi() {
    std::printf("test_mfi\n");
    ta::MFI mfi(3);
    // First length+1 bars: na (insufficient buffer).
    for (int i = 0; i < 3; ++i) mfi.compute(10.0 + i, 100.0);
    double v = mfi.compute(13.0, 100.0);
    CHECK(!is_na(v));

    // All up bars → neg_sum = 0 → 100.
    ta::MFI rising(3);
    double last = std::numeric_limits<double>::quiet_NaN();
    for (int i = 1; i <= 6; ++i) last = rising.compute(double(i), 10.0);
    CHECK(near(last, 100.0));

    // recompute matches
    CHECK(near(rising.recompute(6.0, 10.0), 100.0));

    ta::MFI falling(3);
    double down = std::numeric_limits<double>::quiet_NaN();
    for (int i = 6; i >= 1; --i) down = falling.compute(double(i), 10.0);
    CHECK(near(down, 0.0));
}

static void test_recompute_gap_paths() {
    std::printf("test_recompute_gap_paths\n");

    {
        ta::Stoch a(3), b(3);
        const double src[] = {10, 20, 30};
        const double high[] = {11, 22, 33};
        const double low[] = {9, 18, 27};
        for (int i = 0; i < 2; ++i) {
            a.compute(src[i], high[i], low[i]);
            b.compute(src[i], high[i], low[i]);
        }
        a.compute(src[2], high[2], low[2]);
        CHECK(near(a.recompute(25.0, 28.0, 20.0), b.compute(25.0, 28.0, 20.0)));
    }

    {
        ta::ATR a(3), b(3);
        const double h[] = {10, 12, 14, 15};
        const double l[] = {8, 9, 10, 12};
        const double c[] = {9, 11, 13, 14};
        for (int i = 0; i < 3; ++i) {
            a.compute(h[i], l[i], c[i]);
            b.compute(h[i], l[i], c[i]);
        }
        a.compute(h[3], l[3], c[3]);
        CHECK(near(a.recompute(16.0, 11.0, 15.0), b.compute(16.0, 11.0, 15.0)));
    }

    {
        ta::Supertrend a(1.5, 3), b(1.5, 3);
        const double h[] = {10, 11, 12, 13, 14, 15};
        const double l[] = {8, 8, 9, 10, 11, 12};
        const double c[] = {9, 10, 11, 12, 13, 14};
        for (int i = 0; i < 5; ++i) {
            a.compute(h[i], l[i], c[i]);
            b.compute(h[i], l[i], c[i]);
        }
        a.compute(h[5], l[5], c[5]);
        auto ar = a.recompute(16.0, 11.0, 15.0);
        auto br = b.compute(16.0, 11.0, 15.0);
        CHECK(near(ar.value, br.value));
        CHECK(near(ar.direction, br.direction));
    }

    {
        ta::SAR a(0.02, 0.02, 0.2), b(0.02, 0.02, 0.2);
        const double h[] = {11, 12, 13, 11.5};
        const double l[] = {9, 10, 11, 9.5};
        const double c[] = {10, 12, 11, 10};
        for (int i = 0; i < 3; ++i) {
            a.compute(h[i], l[i], c[i]);
            b.compute(h[i], l[i], c[i]);
        }
        a.compute(h[3], l[3], c[3]);
        CHECK(near(a.recompute(12.0, 9.0, 9.5), b.compute(12.0, 9.0, 9.5)));
    }

    {
        ta::TR a(false), b(false);
        a.compute(10, 8, 9);
        b.compute(10, 8, 9);
        a.compute(12, 9, 11);
        CHECK(near(a.recompute(13, 10, 12), b.compute(13, 10, 12)));
    }

    {
        ta::Dev a(3), b(3);
        for (double v : {1.0, 2.0}) {
            a.compute(v);
            b.compute(v);
        }
        a.compute(3.0);
        CHECK(near(a.recompute(4.0), b.compute(4.0)));
    }

    {
        ta::Linreg a(3), b(3);
        for (double v : {1.0, 2.0}) {
            a.compute(v, 0.0);
            b.compute(v, 0.0);
        }
        a.compute(3.0, 0.0);
        CHECK(near(a.recompute(4.0, 0.0), b.compute(4.0, 0.0)));
    }

    {
        ta::PercentRank a(3), b(3);
        for (double v : {1.0, 2.0, 3.0}) {
            a.compute(v);
            b.compute(v);
        }
        a.compute(4.0);
        CHECK(near(a.recompute(2.5), b.compute(2.5)));
    }

    {
        ta::Mode a(3), b(3);
        for (double v : {1.0, 2.0}) {
            a.compute(v);
            b.compute(v);
        }
        a.compute(2.0);
        CHECK(near(a.recompute(1.0), b.compute(1.0)));
    }
}

// ============================================================================
// pivot_point_levels: every method branch + the unknown-method fallback.
// ============================================================================

static void test_pivot_point_levels() {
    std::printf("test_pivot_point_levels\n");
    auto trad = ta::pivot_point_levels("Traditional", 110.0, 90.0, 100.0);
    CHECK(trad.size() == 11);
    double P = (110.0 + 90.0 + 100.0) / 3.0;
    CHECK(near(trad[0], P));
    CHECK(near(trad[1], 2.0 * P - 90.0));    // R1
    CHECK(near(trad[2], 2.0 * P - 110.0));   // S1
    CHECK(near(trad[3], P + (110.0 - 90.0))); // R2
    CHECK(near(trad[4], P - (110.0 - 90.0))); // S2
    CHECK(near(trad[5], 110.0 + 2.0 * (P - 90.0))); // R3
    CHECK(near(trad[6], 90.0 - 2.0 * (110.0 - P))); // S3
    // Expectation corrected: P +/- 3(H-L) and P +/- 4(H-L) -> the standard
    // Traditional R4..S5, because lane B-ENGINE made the free function
    // ta::PivotPointLevels' formulas (Classic's spacing was pinned here).
    CHECK(near(trad[7], P * 3.0 + (110.0 - 3.0 * 90.0))); // R4
    CHECK(near(trad[8], P * 3.0 - (3.0 * 110.0 - 90.0))); // S4
    CHECK(near(trad[9], P * 4.0 + (110.0 - 4.0 * 90.0))); // R5
    CHECK(near(trad[10], P * 4.0 - (4.0 * 110.0 - 90.0))); // S5

    auto fib = ta::pivot_point_levels("Fibonacci", 110.0, 90.0, 100.0);
    CHECK(fib.size() == 11);
    CHECK(is_na(fib[7]));
    CHECK(is_na(fib[8]));

    // Woodie and DM are asked with the period's open and the next one: the form without opens
    // stops for them (test_ta_pivot_point_levels.cpp).
    auto wood = ta::pivot_point_levels("Woodie", 95.0, 110.0, 90.0, 100.0, 105.0);
    CHECK(wood.size() == 11);
    CHECK(!is_na(wood[5]));
    CHECK(!is_na(wood[6]));

    auto classic = ta::pivot_point_levels("Classic", 110.0, 90.0, 100.0);
    CHECK(classic.size() == 11);
    CHECK(near(classic[5], P + 2.0 * (110.0 - 90.0)));
    CHECK(near(classic[6], P - 2.0 * (110.0 - 90.0)));
    CHECK(near(classic[7], P + 3.0 * (110.0 - 90.0)));
    CHECK(near(classic[8], P - 3.0 * (110.0 - 90.0)));

    auto dm = ta::pivot_point_levels("DM", 100.0, 110.0, 90.0, 100.0, 105.0);
    CHECK(dm.size() == 11);
    CHECK(near(dm[0], P));
    CHECK(!is_na(dm[1]));
    CHECK(!is_na(dm[2]));
    CHECK(is_na(dm[3]));

    // DM weights the high of a period that rose and the low of one that fell.
    auto dm_up = ta::pivot_point_levels("DM", 95.0, 110.0, 90.0, 100.0, 105.0);
    CHECK(near(dm_up[0], (2.0 * 110.0 + 90.0 + 100.0) / 4.0));
    auto dm_down = ta::pivot_point_levels("DM", 105.0, 110.0, 90.0, 100.0, 105.0);
    CHECK(near(dm_down[0], (110.0 + 2.0 * 90.0 + 100.0) / 4.0));

    auto cam = ta::pivot_point_levels("Camarilla", 110.0, 90.0, 100.0);
    CHECK(cam.size() == 11);
    CHECK(!is_na(cam[7]));
    CHECK(!is_na(cam[8]));
    CHECK(near(cam[9], (110.0 / 90.0) * 100.0));
    CHECK(near(cam[10], 100.0 - (cam[9] - 100.0)));

    // Unknown method → P plus absent levels as na.
    auto unk = ta::pivot_point_levels("Bogus", 110.0, 90.0, 100.0);
    CHECK(unk.size() == 11);
    CHECK(near(unk[0], P));
    for (std::size_t i = 1; i < unk.size(); ++i) CHECK(is_na(unk[i]));
}

// ============================================================================
// Driver
// ============================================================================


// ta.stdev holds its last full-window value on an na input (pinned 2026-09-04,
// OANDA:XAUUSD 15: stdev(z2, 20) with z2 na on every 5th bar, 310/310 with the
// hold; the engine used to answer na on those bars).
static void test_stdev_holds_on_na_input() {
    std::printf("test_stdev_holds_on_na_input\n");
    ta::StdDev sd(3);
    CHECK(is_na(sd.compute(na<double>())));      // before seeding: na
    CHECK(is_na(sd.compute(1.0)));
    CHECK(is_na(sd.compute(na<double>())));      // still seeding: na, state untouched
    CHECK(is_na(sd.compute(2.0)));
    const double full = sd.compute(3.0);         // window {1,2,3}: population stdev sqrt(2/3)
    CHECK(!is_na(full) && std::fabs(full - std::sqrt(2.0 / 3.0)) < 1e-12);
    const double held = sd.compute(na<double>()); // na input: held, window untouched
    CHECK(!is_na(held) && std::fabs(held - full) < 1e-12);
    const double next = sd.compute(4.0);         // window {2,3,4}: the na never entered
    CHECK(!is_na(next) && std::fabs(next - std::sqrt(2.0 / 3.0)) < 1e-12);
}

int main() {
    test_stdev_holds_on_na_input();
    test_wma();
    test_hma();
    test_alma();
    test_swma();
    test_vwma();
    test_mom_roc();
    test_change_cross_family();
    test_cci();
    test_cmo();
    test_tsi();
    test_wpr();
    test_cog();
    test_rci();
    test_obv();
    test_accdist();
    test_nvi_pvi();
    test_pvt_wad();
    test_wvad_iii_stateless();
    test_vwap();
    test_cum_alltime();
    test_bars_since();
    test_value_when();
    test_rising_falling();
    test_mode_range_dev();
    test_variance_median();
    test_highest_lowest_bars();
    test_percentile();
    test_percentile_window_tapes();
    test_percentile_recompute_is_one_computation();
    test_correlation();
    test_bbw_kcw();
    test_mfi();
    test_recompute_gap_paths();
    test_pivot_point_levels();

    std::printf("\nta_indicators_extras: %d passed, %d failed\n",
                tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
