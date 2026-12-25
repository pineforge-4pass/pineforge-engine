# Trade comparison

**Equal terms:** both engines read the same prices from the bar with which TradingView's own run began (31 March 2025, 00:00 UTC; 5 April for eleven strategies, 1 January 2020 for 042) and know the market's smallest quantity, 0.0001. Account and averages are empty at that bar. PineForge 2.0.0 is the released image, PyneCore 6.18.1 the package from PyPI, both run on 2026-12-25 by `equal_terms.py`.

**Staged:** graded here: PineForge, PyneCore; vectorbt: ⏳ *not told, see summary.md*.

Each strategy runs through PineForge, PyneCore and (where a `strategy_vbt.py` port exists) vectorbt on the same 53,929-bar Binance ETH/USDT-USDT 15m feed and is graded against its TradingView tape by the canonical corpus rubric, `scripts/verify_corpus.py::analyze_strategy` (align-then-trim common window, fragment consolidation, range-end mark pairing, exact-count and ≥99% coverage gates for *excellent*, prices within half a tick, sizes within half a step, `inputs.json` overrides). PineTS runs only the canonical indicator script here and is excluded.

### 001-analyzer-anvil-percent-costs-01  *(corpus, profile: strict)*

- TV closed trades: **325**
- **PineForge** 🟢 **excellent**  (emitted 325; in window engine 325 / TV 325; matched 325; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 325; in window engine 325 / TV 325; matched 325; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 002-analyzer-parity-percent-of-equity-sizing-01  *(corpus, profile: strict)*

- TV closed trades: **57**
- **PineForge** 🟢 **excellent**  (emitted 58; in window engine 57 / TV 57; matched 57; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 58; in window engine 57 / TV 57; matched 57; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 003-array-atlas-momentum-rotation-01  *(corpus, profile: strict)*

- TV closed trades: **930**
- **PineForge** 🟢 **excellent**  (emitted 931; in window engine 930 / TV 930; matched 930; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 931; in window engine 930 / TV 930; matched 930; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 004-barstate-isconfirmed-magnifier-off-01b  *(corpus, profile: strict)*

- TV closed trades: **876**
- **PineForge** 🟢 **excellent**  (emitted 878; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 878; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 005-bracket-compass-partial-ladder-01  *(corpus, profile: strict)*

- TV closed trades: **836**
- **PineForge** 🟢 **excellent**  (emitted 838; in window engine 418 / TV 418; matched 418; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 838; in window engine 418 / TV 418; matched 418; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 006-bracket-exit-tp-sl-fixed-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 007-bracket-tp-sl-oca-reduce-isolate-01  *(corpus, profile: strict)*

- TV closed trades: **2256**
- **PineForge** 🟢 **excellent**  (emitted 2260; in window engine 2256 / TV 2256; matched 2256; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2260; in window engine 2256 / TV 2256; matched 2256; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 008-bracket-trail-points-no-offset-explicit-01  *(corpus, profile: production)*

- TV closed trades: **788**
- **PineForge** 🟢 **excellent**  (emitted 789; in window engine 788 / TV 788; matched 788; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 789; in window engine 788 / TV 788; matched 788; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 009-bracket-trail-points-with-offset-only-01  *(corpus, profile: production)*

- TV closed trades: **774**
- **PineForge** 🟢 **excellent**  (emitted 775; in window engine 774 / TV 774; matched 774; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 775; in window engine 774 / TV 774; matched 774; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 010-cap-gatekeeper-intraday-risk-01  *(corpus, profile: strict)*

- TV closed trades: **302**
- **PineForge** 🟢 **excellent**  (emitted 303; in window engine 302 / TV 302; matched 302; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 303; in window engine 302 / TV 302; matched 302; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 011-composite-4emarsi-rsi-pullback-latch-01  *(corpus, profile: strict)*

- TV closed trades: **822**
- **PineForge** 🟢 **excellent**  (emitted 825; in window engine 822 / TV 822; matched 822; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 825; in window engine 822 / TV 822; matched 822; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 012-composite-boscurv-integration-01  *(corpus, profile: strict)*

- TV closed trades: **1032**
- **PineForge** 🟢 **excellent**  (emitted 1036; in window engine 1032 / TV 1032; matched 1032; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1036; in window engine 1032 / TV 1032; matched 1032; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 013-composite-boscurv-pivot-bos-trigger-01  *(corpus, profile: strict)*

- TV closed trades: **912**
- **PineForge** 🟢 **excellent**  (emitted 916; in window engine 912 / TV 912; matched 912; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 916; in window engine 912 / TV 912; matched 912; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 014-composite-ies-adx-regime-classify-01  *(corpus, profile: strict)*

- TV closed trades: **687**
- **PineForge** 🟢 **excellent**  (emitted 689; in window engine 687 / TV 687; matched 687; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 689; in window engine 687 / TV 687; matched 687; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 015-composite-ies-cooldown-daily-cap-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 734; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 734; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 016-composite-kanuck-calc-on-every-tick-01  *(corpus, profile: strict)*

- TV closed trades: **362**
- **PineForge** 🟢 **excellent**  (emitted 363; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 363; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 017-composite-kkb-ema-atr-breakout-band-01  *(corpus, profile: strict)*

- TV closed trades: **647**
- **PineForge** 🟢 **excellent**  (emitted 651; in window engine 647 / TV 647; matched 647; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 651; in window engine 647 / TV 647; matched 647; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 018-composite-kkb-kalman-filter-1d-01  *(corpus, profile: strict)*

- TV closed trades: **5525**
- **PineForge** 🟢 **excellent**  (emitted 5532; in window engine 5525 / TV 5525; matched 5525; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 5532; in window engine 5525 / TV 5525; matched 5525; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 019-composite-kkb-margin-100-pct-01  *(corpus, profile: strict)*

- TV closed trades: **2542**
- **PineForge** 🟢 **excellent**  (emitted 2545; in window engine 2542 / TV 2542; matched 2542; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2545; in window engine 2542 / TV 2542; matched 2542; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 020-composite-marketshift-pivot-state-machine-01  *(corpus, profile: strict)*

- TV closed trades: **912**
- **PineForge** 🟢 **excellent**  (emitted 916; in window engine 912 / TV 912; matched 912; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 916; in window engine 912 / TV 912; matched 912; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 021-composite-scalping-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3121**
- **PineForge** 🟢 **excellent**  (emitted 3124; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3124; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 022-composite-trendmaster-line-new-projection-01  *(corpus, profile: strict)*

- TV closed trades: **1602**
- **PineForge** 🟢 **excellent**  (emitted 1602; in window engine 1602 / TV 1602; matched 1602; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1602; in window engine 1602 / TV 1602; matched 1602; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 023-composite-trendmaster-three-tier-ema-state-01  *(corpus, profile: strict)*

- TV closed trades: **225**
- **PineForge** 🟢 **excellent**  (emitted 225; in window engine 225 / TV 225; matched 225; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 225; in window engine 225 / TV 225; matched 225; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 024-composite-trendmaster-trend-momentum-structure-gate-01  *(corpus, profile: strict)*

- TV closed trades: **363**
- **PineForge** 🟢 **excellent**  (emitted 363; in window engine 363 / TV 363; matched 363; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 363; in window engine 363 / TV 363; matched 363; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 025-composite-vcp-rsi-smooth-divergence-01  *(corpus, profile: strict)*

- TV closed trades: **143**
- **PineForge** 🟢 **excellent**  (emitted 144; in window engine 143 / TV 143; matched 143; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 144; in window engine 143 / TV 143; matched 143; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 026-composite-vcp-vol-zscore-anomaly-01  *(corpus, profile: strict)*

- TV closed trades: **594**
- **PineForge** 🟢 **excellent**  (emitted 594; in window engine 594 / TV 594; matched 594; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 594; in window engine 594 / TV 594; matched 594; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 027-composite-wunderscalper-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3121**
- **PineForge** 🟢 **excellent**  (emitted 3124; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3124; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 028-drawing-line-level-breakout  *(corpus, profile: strict)*

- TV closed trades: **2285**
- **PineForge** 🟢 **excellent**  (emitted 2287; in window engine 2285 / TV 2285; matched 2285; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2287; in window engine 2285 / TV 2285; matched 2285; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 029-drawing-visual-noise-geometry  *(corpus, profile: strict)*

- TV closed trades: **2991**
- **PineForge** 🟢 **excellent**  (emitted 2995; in window engine 2991 / TV 2991; matched 2991; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2995; in window engine 2991 / TV 2991; matched 2991; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 030-input-source-subscript-hl2-01  *(corpus, profile: strict)*

- TV closed trades: **16472**
- **PineForge** 🟢 **excellent**  (emitted 16497; in window engine 16472 / TV 16472; matched 16472; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 16497; in window engine 16472 / TV 16472; matched 16472; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 031-magnifier-tick-dist-volume-weighted-on-01  *(corpus, profile: strict)*

- TV closed trades: **876**
- **PineForge** 🟢 **excellent**  (emitted 878; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 878; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 032-map-mosaic-regime-weight-01  *(corpus, profile: strict)*

- TV closed trades: **836**
- **PineForge** 🟢 **excellent**  (emitted 839; in window engine 836 / TV 836; matched 836; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 839; in window engine 836 / TV 836; matched 836; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 033-math-kiln-power-efficiency-01  *(corpus, profile: strict)*

- TV closed trades: **28**
- **PineForge** 🟢 **excellent**  (emitted 28; in window engine 28 / TV 28; matched 28; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 28; in window engine 28 / TV 28; matched 28; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 034-matrix-bool-mask-transpose-roundtrip-01  *(corpus, profile: strict)*

- TV closed trades: **779**
- **PineForge** 🟢 **excellent**  (emitted 781; in window engine 779 / TV 779; matched 779; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 781; in window engine 779 / TV 779; matched 779; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 035-matrix-cadence-transpose-pairs-01  *(corpus, profile: strict)*

- TV closed trades: **2358**
- **PineForge** 🟢 **excellent**  (emitted 2361; in window engine 2358 / TV 2358; matched 2358; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2361; in window engine 2358 / TV 2358; matched 2358; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 036-matrix-eigen-covariance-01  *(corpus, profile: strict)*

- TV closed trades: **542**
- **PineForge** 🟢 **excellent**  (emitted 542; in window engine 542 / TV 542; matched 542; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 542; in window engine 542 / TV 542; matched 542; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 037-mtf-daily-array-median-percentrank-01  *(corpus, profile: strict)*

- TV closed trades: **386**
- **PineForge** 🟢 **excellent**  (emitted 386; in window engine 386 / TV 386; matched 386; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 386; in window engine 386 / TV 386; matched 386; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 038-mtf-dual-tf-60-240-rising-01  *(corpus, profile: strict)*

- TV closed trades: **804**
- **PineForge** 🟢 **excellent**  (emitted 805; in window engine 804 / TV 804; matched 804; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 805; in window engine 804 / TV 804; matched 804; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 039-mtf-htf-60-close-change-baseline-01  *(corpus, profile: strict)*

- TV closed trades: **9451**
- **PineForge** 🟢 **excellent**  (emitted 9466; in window engine 9451 / TV 9451; matched 9451; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 9466; in window engine 9451 / TV 9451; matched 9451; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 040-mtf-htf-weekly-sma-cross-01  *(corpus, profile: strict)*

- TV closed trades: **102**
- **PineForge** 🟢 **excellent**  (emitted 102; in window engine 102 / TV 102; matched 102; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 102; in window engine 102 / TV 102; matched 102; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 041-mtf-orbit-trend-01  *(corpus, profile: strict)*

- TV closed trades: **289**
- **PineForge** 🟢 **excellent**  (emitted 289; in window engine 289 / TV 289; matched 289; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 289; in window engine 289 / TV 289; matched 289; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 042-mtf-triple-tf-macd-hist-confluence-01  *(corpus, profile: strict)*

- TV closed trades: **152**
- **PineForge** 🟢 **excellent**  (emitted 152; in window engine 152 / TV 152; matched 152; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 152; in window engine 152 / TV 152; matched 152; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 043-na-deep-history-int-na-01  *(corpus, profile: strict)*

- TV closed trades: **105**
- **PineForge** 🟢 **excellent**  (emitted 105; in window engine 105 / TV 105; matched 105; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 105; in window engine 105 / TV 105; matched 105; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 044-oca-multi-bracket-isolation-01  *(corpus, profile: strict)*

- TV closed trades: **1250**
- **PineForge** 🟢 **excellent**  (emitted 1250; in window engine 625 / TV 625; matched 625; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1250; in window engine 625 / TV 625; matched 625; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 045-oca-raw-strategy-order-reduce-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 046-order-close-immediate-vs-next-bar-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 047-order-cross-exit-close-same-pass-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 048-order-deferred-flip-guaranteed-gap-stops-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 049-order-dual-four-bar-stop-no-close-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 050-order-dual-stop-open-low-first-path-01  *(corpus, profile: strict)*

- TV closed trades: **213**
- **PineForge** 🟢 **excellent**  (emitted 213; in window engine 213 / TV 213; matched 213; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 213; in window engine 213 / TV 213; matched 213; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 051-order-dual-stop-source-order-short-first-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 052-order-entry-implicit-reversal-exit-01  *(corpus, profile: strict)*

- TV closed trades: **1197**
- **PineForge** 🟢 **excellent**  (emitted 1200; in window engine 1197 / TV 1197; matched 1197; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1200; in window engine 1197 / TV 1197; matched 1197; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 053-order-flip-stop-no-paired-close-01  *(corpus, profile: strict)*

- TV closed trades: **729**
- **PineForge** 🟢 **excellent**  (emitted 730; in window engine 729 / TV 729; matched 729; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 730; in window engine 729 / TV 729; matched 729; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 054-order-keystone-limit-replace-01  *(corpus, profile: strict)*

- TV closed trades: **686**
- **PineForge** 🟢 **excellent**  (emitted 687; in window engine 686 / TV 686; matched 686; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 687; in window engine 686 / TV 686; matched 686; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 055-order-one-side-four-bar-far-opposite-01  *(corpus, profile: strict)*

- TV closed trades: **382**
- **PineForge** 🟢 **excellent**  (emitted 383; in window engine 382 / TV 382; matched 382; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 383; in window engine 382 / TV 382; matched 382; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 056-order-process-on-close-true-01  *(corpus, profile: strict)*

- TV closed trades: **862**
- **PineForge** 🟢 **excellent**  (emitted 864; in window engine 862 / TV 862; matched 862; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 864; in window engine 862 / TV 862; matched 862; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 057-order-same-id-market-entry-repeat-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 058-order-same-id-stop-after-flat-01  *(corpus, profile: strict)*

- TV closed trades: **768**
- **PineForge** 🟢 **excellent**  (emitted 770; in window engine 768 / TV 768; matched 768; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 770; in window engine 768 / TV 768; matched 768; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 059-order-stop-entry-cancel-opposite-01  *(corpus, profile: strict)*

- TV closed trades: **1747**
- **PineForge** 🟢 **excellent**  (emitted 1752; in window engine 1747 / TV 1747; matched 1747; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1752; in window engine 1747 / TV 1747; matched 1747; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 060-order-stop-entry-touch-boundary-01  *(corpus, profile: strict)*

- TV closed trades: **593**
- **PineForge** 🟢 **excellent**  (emitted 593; in window engine 593 / TV 593; matched 593; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 593; in window engine 593 / TV 593; matched 593; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 061-pyramid-deferred-flip-close-all-01  *(corpus, profile: strict)*

- TV closed trades: **2371**
- **PineForge** 🟢 **excellent**  (emitted 2375; in window engine 2371 / TV 2371; matched 2371; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 2374; in window engine 2370 / TV 2371; matched 2370; coverage 100.0%)
    - count delta: `0.0422%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.04%
- **vectorbt** ⏳ not told, see summary.md

### 062-pyramid-flip-stop-pyramiding-2-01  *(corpus, profile: strict)*

- TV closed trades: **849**
- **PineForge** 🟢 **excellent**  (emitted 852; in window engine 849 / TV 849; matched 849; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 852; in window engine 849 / TV 849; matched 849; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 063-session-borough-new-york-01  *(corpus, profile: strict)*

- TV closed trades: **159**
- **PineForge** 🟢 **excellent**  (emitted 159; in window engine 159 / TV 159; matched 159; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 159; in window engine 159 / TV 159; matched 159; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 064-session-ny-spring-forward-dst-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 065-stats-ledger-outcome-throttle-01  *(corpus, profile: strict)*

- TV closed trades: **425**
- **PineForge** 🟢 **excellent**  (emitted 426; in window engine 425 / TV 425; matched 425; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 426; in window engine 425 / TV 425; matched 425; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 066-syntax-glyph-string-regex-01  *(corpus, profile: strict)*

- TV closed trades: **271**
- **PineForge** 🟢 **excellent**  (emitted 272; in window engine 271 / TV 271; matched 271; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 272; in window engine 271 / TV 271; matched 271; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 067-ta-aperture-cog-linreg-01  *(corpus, profile: strict)*

- TV closed trades: **530**
- **PineForge** 🟢 **excellent**  (emitted 530; in window engine 530 / TV 530; matched 530; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 530; in window engine 530 / TV 530; matched 530; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 068-ta-bb-rsi-mean-reversion-01  *(corpus, profile: strict)*

- TV closed trades: **532**
- **PineForge** 🟢 **excellent**  (emitted 534; in window engine 532 / TV 532; matched 532; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 534; in window engine 532 / TV 532; matched 532; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 069-ta-closedtrades-risk-introspection-01  *(corpus, profile: strict)*

- TV closed trades: **807**
- **PineForge** 🟢 **excellent**  (emitted 811; in window engine 807 / TV 807; matched 807; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 811; in window engine 807 / TV 807; matched 807; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 070-ta-cog-10-signal-cross-01  *(corpus, profile: strict)*

- TV closed trades: **5846**
- **PineForge** 🟢 **excellent**  (emitted 5853; in window engine 5846 / TV 5846; matched 5846; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 5853; in window engine 5846 / TV 5846; matched 5846; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 071-ta-dual-thrust-open-anchored-range-01  *(corpus, profile: strict)*

- TV closed trades: **3079**
- **PineForge** 🟢 **excellent**  (emitted 3080; in window engine 3079 / TV 3079; matched 3079; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3080; in window engine 3079 / TV 3079; matched 3079; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 072-ta-highestbars-lowestbars-breakout-01  *(corpus, profile: strict)*

- TV closed trades: **1715**
- **PineForge** 🟢 **excellent**  (emitted 1719; in window engine 1715 / TV 1715; matched 1715; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1719; in window engine 1715 / TV 1715; matched 1715; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 073-ta-inside-bar-engulfing-01  *(corpus, profile: strict)*

- TV closed trades: **3645**
- **PineForge** 🟢 **excellent**  (emitted 3652; in window engine 3645 / TV 3645; matched 3645; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3652; in window engine 3645 / TV 3645; matched 3645; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 074-ta-macd-histogram-reversal-01  *(corpus, profile: strict)*

- TV closed trades: **3027**
- **PineForge** 🟢 **excellent**  (emitted 3030; in window engine 3027 / TV 3027; matched 3027; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3030; in window engine 3027 / TV 3027; matched 3027; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 075-ta-mantle-keltner-regime-01  *(corpus, profile: strict)*

- TV closed trades: **379**
- **PineForge** 🟢 **excellent**  (emitted 380; in window engine 379 / TV 379; matched 379; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 380; in window engine 379 / TV 379; matched 379; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 076-ta-obv-ema-cross-01  *(corpus, profile: strict)*

- TV closed trades: **5330**
- **PineForge** 🟢 **excellent**  (emitted 5337; in window engine 5330 / TV 5330; matched 5330; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 5337; in window engine 5330 / TV 5330; matched 5330; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 077-ta-pivot-array-unshift-pop-01  *(corpus, profile: strict)*

- TV closed trades: **899**
- **PineForge** 🟢 **excellent**  (emitted 903; in window engine 899 / TV 899; matched 899; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 903; in window engine 899 / TV 899; matched 899; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 078-ta-pivot-atr-stop-target-01  *(corpus, profile: strict)*

- TV closed trades: **1753**
- **PineForge** 🟢 **excellent**  (emitted 1757; in window engine 1753 / TV 1753; matched 1753; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1757; in window engine 1753 / TV 1753; matched 1753; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 079-ta-pivot-confirmed-break-01  *(corpus, profile: strict)*

- TV closed trades: **1124**
- **PineForge** 🟢 **excellent**  (emitted 1128; in window engine 1124 / TV 1124; matched 1124; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1128; in window engine 1124 / TV 1124; matched 1124; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 080-ta-plumbline-pvt-vwma-01  *(corpus, profile: strict)*

- TV closed trades: **1371**
- **PineForge** 🟢 **excellent**  (emitted 1374; in window engine 1371 / TV 1371; matched 1371; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1374; in window engine 1371 / TV 1371; matched 1371; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 081-ta-rsi-bb-self-bands-01  *(corpus, profile: strict)*

- TV closed trades: **385**
- **PineForge** 🟢 **excellent**  (emitted 385; in window engine 385 / TV 385; matched 385; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 385; in window engine 385 / TV 385; matched 385; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 082-ta-rsi14-cross-50-01  *(corpus, profile: strict)*

- TV closed trades: **4720**
- **PineForge** 🟢 **excellent**  (emitted 4727; in window engine 4720 / TV 4720; matched 4720; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4727; in window engine 4720 / TV 4720; matched 4720; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 083-ta-rsi14-gt60-lt45-no-matrix-01  *(corpus, profile: strict)*

- TV closed trades: **790**
- **PineForge** 🟢 **excellent**  (emitted 792; in window engine 790 / TV 790; matched 790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 792; in window engine 790 / TV 790; matched 790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 084-ta-sar-flip-entry-01  *(corpus, profile: strict)*

- TV closed trades: **3104**
- **PineForge** 🟢 **excellent**  (emitted 3109; in window engine 3104 / TV 3104; matched 3104; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3109; in window engine 3104 / TV 3104; matched 3104; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 085-ta-stdev-sma-expansion-break-01  *(corpus, profile: strict)*

- TV closed trades: **882**
- **PineForge** 🟢 **excellent**  (emitted 886; in window engine 882 / TV 882; matched 882; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 886; in window engine 882 / TV 882; matched 882; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 086-ta-str-match-regex-filter-01  *(corpus, profile: strict)*

- TV closed trades: **1934**
- **PineForge** 🟢 **excellent**  (emitted 1936; in window engine 1934 / TV 1934; matched 1934; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟠 **weak**  (emitted 1529; in window engine 1527 / TV 1934; matched 961; coverage 49.7%)
    - count delta: `79.5760%` (abs 1539)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.5070%`
    - PnL   p90:   `241.2991%`
    - gates: count Δ 79.58%; exit p90 0.5070%; pnl p90 241.2991%; coverage 49.7%
- **vectorbt** ⏳ not told, see summary.md

### 087-ta-torque-tsi-signal-01  *(corpus, profile: strict)*

- TV closed trades: **402**
- **PineForge** 🟢 **excellent**  (emitted 403; in window engine 402 / TV 402; matched 402; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 403; in window engine 402 / TV 402; matched 402; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 088-ta-vwma-vs-sma-divergence-01  *(corpus, profile: strict)*

- TV closed trades: **2790**
- **PineForge** 🟢 **excellent**  (emitted 2794; in window engine 2790 / TV 2790; matched 2790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2794; in window engine 2790 / TV 2790; matched 2790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 089-ta-wpr-14-bands-01  *(corpus, profile: strict)*

- TV closed trades: **1860**
- **PineForge** 🟢 **excellent**  (emitted 1864; in window engine 1860 / TV 1860; matched 1860; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1864; in window engine 1860 / TV 1860; matched 1860; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 090-ta-zenith-rci-wpr-01  *(corpus, profile: strict)*

- TV closed trades: **949**
- **PineForge** 🟢 **excellent**  (emitted 951; in window engine 949 / TV 949; matched 949; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 951; in window engine 949 / TV 949; matched 949; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 091-udt-method-drives-strategy-entry-01  *(corpus, profile: strict)*

- TV closed trades: **1645**
- **PineForge** 🟢 **excellent**  (emitted 1648; in window engine 1645 / TV 1645; matched 1645; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1648; in window engine 1645 / TV 1645; matched 1645; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 092-udt-method-extra-primitive-args-01  *(corpus, profile: strict)*

- TV closed trades: **2522**
- **PineForge** 🟢 **excellent**  (emitted 2525; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2525; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 093-udt-method-in-switch-arms-01  *(corpus, profile: strict)*

- TV closed trades: **404**
- **PineForge** 🟢 **excellent**  (emitted 405; in window engine 404 / TV 404; matched 404; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 405; in window engine 404 / TV 404; matched 404; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 094-udt-method-in-while-loop-01  *(corpus, profile: strict)*

- TV closed trades: **306**
- **PineForge** 🟢 **excellent**  (emitted 307; in window engine 306 / TV 306; matched 306; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 307; in window engine 306 / TV 306; matched 306; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 095-udt-method-reads-strategy-state-01  *(corpus, profile: strict)*

- TV closed trades: **708**
- **PineForge** 🟢 **excellent**  (emitted 710; in window engine 708 / TV 708; matched 708; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 710; in window engine 708 / TV 708; matched 708; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 096-udt-method-tuple-return-destructure-01  *(corpus, profile: strict)*

- TV closed trades: **1101**
- **PineForge** 🟢 **excellent**  (emitted 1104; in window engine 1101 / TV 1101; matched 1101; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1104; in window engine 1101 / TV 1101; matched 1101; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 097-udt-method-udt-return-from-func-01  *(corpus, profile: strict)*

- TV closed trades: **134**
- **PineForge** 🟢 **excellent**  (emitted 136; in window engine 134 / TV 134; matched 134; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 136; in window engine 134 / TV 134; matched 134; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 098-udt-method-var-instance-streak-01  *(corpus, profile: strict)*

- TV closed trades: **1013**
- **PineForge** 🟢 **excellent**  (emitted 1017; in window engine 1013 / TV 1013; matched 1013; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1017; in window engine 1013 / TV 1013; matched 1013; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 099-udt-tessellate-tuple-method-01  *(corpus, profile: strict)*

- TV closed trades: **426**
- **PineForge** 🟢 **excellent**  (emitted 428; in window engine 426 / TV 426; matched 426; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 428; in window engine 426 / TV 426; matched 426; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 100-vwap-bands-mean-reversion-2sigma-01  *(corpus, profile: strict)*

- TV closed trades: **241**
- **PineForge** 🟢 **excellent**  (emitted 241; in window engine 241 / TV 241; matched 241; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 241; in window engine 241 / TV 241; matched 241; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md
