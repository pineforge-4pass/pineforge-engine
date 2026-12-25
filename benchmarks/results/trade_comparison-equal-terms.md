# Trade comparison

**Equal terms:** both engines read the same prices from the bar with which TradingView's own run began (31 March 2025, 00:00 UTC; 5 April for eleven strategies) and know the market's smallest quantity, 0.0001. Account and averages are empty at that bar. PineForge 2.0.0 is the released image, PyneCore 6.18.1 the package from PyPI, both run on 2026-12-25. This price file has 38,365 bars, 37,885 for the eleven.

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

- TV closed trades: **871**
- **PineForge** 🟢 **excellent**  (emitted 878; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 878; in window engine 871 / TV 871; matched 871; coverage 100.0%)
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

- TV closed trades: **366**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 007-bracket-tp-sl-oca-reduce-isolate-01  *(corpus, profile: strict)*

- TV closed trades: **2240**
- **PineForge** 🟢 **excellent**  (emitted 2260; in window engine 2240 / TV 2240; matched 2240; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2260; in window engine 2240 / TV 2240; matched 2240; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 008-bracket-trail-points-no-offset-explicit-01  *(corpus, profile: production)*

- TV closed trades: **782**
- **PineForge** 🟢 **excellent**  (emitted 789; in window engine 782 / TV 782; matched 782; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 789; in window engine 782 / TV 782; matched 782; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 009-bracket-trail-points-with-offset-only-01  *(corpus, profile: production)*

- TV closed trades: **710**
- **PineForge** 🟢 **excellent**  (emitted 775; in window engine 710 / TV 710; matched 710; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 775; in window engine 710 / TV 710; matched 710; coverage 100.0%)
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

- TV closed trades: **816**
- **PineForge** 🟢 **excellent**  (emitted 825; in window engine 816 / TV 816; matched 816; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 825; in window engine 816 / TV 816; matched 816; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 012-composite-boscurv-integration-01  *(corpus, profile: strict)*

- TV closed trades: **1026**
- **PineForge** 🟢 **excellent**  (emitted 1036; in window engine 1026 / TV 1026; matched 1026; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1036; in window engine 1026 / TV 1026; matched 1026; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 013-composite-boscurv-pivot-bos-trigger-01  *(corpus, profile: strict)*

- TV closed trades: **906**
- **PineForge** 🟢 **excellent**  (emitted 916; in window engine 906 / TV 906; matched 906; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 916; in window engine 906 / TV 906; matched 906; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 014-composite-ies-adx-regime-classify-01  *(corpus, profile: strict)*

- TV closed trades: **682**
- **PineForge** 🟢 **excellent**  (emitted 689; in window engine 682 / TV 682; matched 682; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 689; in window engine 682 / TV 682; matched 682; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 015-composite-ies-cooldown-daily-cap-01  *(corpus, profile: strict)*

- TV closed trades: **727**
- **PineForge** 🟢 **excellent**  (emitted 734; in window engine 727 / TV 727; matched 727; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 734; in window engine 727 / TV 727; matched 727; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 016-composite-kanuck-calc-on-every-tick-01  *(corpus, profile: strict)*

- TV closed trades: **361**
- **PineForge** 🟢 **excellent**  (emitted 363; in window engine 361 / TV 361; matched 361; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 363; in window engine 361 / TV 361; matched 361; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 017-composite-kkb-ema-atr-breakout-band-01  *(corpus, profile: strict)*

- TV closed trades: **641**
- **PineForge** 🟢 **excellent**  (emitted 651; in window engine 641 / TV 641; matched 641; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 651; in window engine 641 / TV 641; matched 641; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 018-composite-kkb-kalman-filter-1d-01  *(corpus, profile: strict)*

- TV closed trades: **5487**
- **PineForge** 🟢 **excellent**  (emitted 5532; in window engine 5487 / TV 5487; matched 5487; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 5532; in window engine 5487 / TV 5487; matched 5487; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 019-composite-kkb-margin-100-pct-01  *(corpus, profile: strict)*

- TV closed trades: **2522**
- **PineForge** 🟢 **excellent**  (emitted 2545; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2545; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 020-composite-marketshift-pivot-state-machine-01  *(corpus, profile: strict)*

- TV closed trades: **906**
- **PineForge** 🟢 **excellent**  (emitted 916; in window engine 906 / TV 906; matched 906; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 916; in window engine 906 / TV 906; matched 906; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 021-composite-scalping-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3097**
- **PineForge** 🟢 **excellent**  (emitted 3124; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3124; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 022-composite-trendmaster-line-new-projection-01  *(corpus, profile: strict)*

- TV closed trades: **1592**
- **PineForge** 🟢 **excellent**  (emitted 1602; in window engine 1592 / TV 1592; matched 1592; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1602; in window engine 1592 / TV 1592; matched 1592; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 023-composite-trendmaster-three-tier-ema-state-01  *(corpus, profile: strict)*

- TV closed trades: **224**
- **PineForge** 🟢 **excellent**  (emitted 225; in window engine 224 / TV 224; matched 224; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 225; in window engine 224 / TV 224; matched 224; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 024-composite-trendmaster-trend-momentum-structure-gate-01  *(corpus, profile: strict)*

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

### 025-composite-vcp-rsi-smooth-divergence-01  *(corpus, profile: strict)*

- TV closed trades: **142**
- **PineForge** 🟢 **excellent**  (emitted 144; in window engine 142 / TV 142; matched 142; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 144; in window engine 142 / TV 142; matched 142; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 026-composite-vcp-vol-zscore-anomaly-01  *(corpus, profile: strict)*

- TV closed trades: **591**
- **PineForge** 🟢 **excellent**  (emitted 594; in window engine 591 / TV 591; matched 591; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 594; in window engine 591 / TV 591; matched 591; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 027-composite-wunderscalper-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3097**
- **PineForge** 🟢 **excellent**  (emitted 3124; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3124; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 028-drawing-line-level-breakout  *(corpus, profile: strict)*

- TV closed trades: **2265**
- **PineForge** 🟢 **excellent**  (emitted 2287; in window engine 2265 / TV 2265; matched 2265; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2287; in window engine 2265 / TV 2265; matched 2265; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 029-drawing-visual-noise-geometry  *(corpus, profile: strict)*

- TV closed trades: **2969**
- **PineForge** 🟢 **excellent**  (emitted 2995; in window engine 2969 / TV 2969; matched 2969; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2995; in window engine 2969 / TV 2969; matched 2969; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 030-input-source-subscript-hl2-01  *(corpus, profile: strict)*

- TV closed trades: **16347**
- **PineForge** 🟢 **excellent**  (emitted 16497; in window engine 16347 / TV 16347; matched 16347; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 16497; in window engine 16347 / TV 16347; matched 16347; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 031-magnifier-tick-dist-volume-weighted-on-01  *(corpus, profile: strict)*

- TV closed trades: **871**
- **PineForge** 🟢 **excellent**  (emitted 878; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 878; in window engine 871 / TV 871; matched 871; coverage 100.0%)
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

- TV closed trades: **774**
- **PineForge** 🟢 **excellent**  (emitted 781; in window engine 774 / TV 774; matched 774; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 781; in window engine 774 / TV 774; matched 774; coverage 100.0%)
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

- TV closed trades: **362**
- **PineForge** 🟢 **excellent**  (emitted 386; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 386; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 038-mtf-dual-tf-60-240-rising-01  *(corpus, profile: strict)*

- TV closed trades: **736**
- **PineForge** 🟢 **excellent**  (emitted 805; in window engine 736 / TV 736; matched 736; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 805; in window engine 736 / TV 736; matched 736; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 039-mtf-htf-60-close-change-baseline-01  *(corpus, profile: strict)*

- TV closed trades: **8779**
- **PineForge** 🟢 **excellent**  (emitted 9466; in window engine 8779 / TV 8779; matched 8779; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 9466; in window engine 8779 / TV 8779; matched 8779; coverage 100.0%)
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

- TV closed trades: **24**
- **PineForge** 🟢 **excellent**  (emitted 26; in window engine 24 / TV 24; matched 24; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 26; in window engine 24 / TV 24; matched 24; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 043-na-deep-history-int-na-01  *(corpus, profile: strict)*

- TV closed trades: **106**
- **PineForge** 🟢 **strong**  (emitted 105; in window engine 105 / TV 106; matched 105; coverage 99.1%)
    - count delta: `0.9434%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.94%
- **PyneCore** 🟢 **strong**  (emitted 105; in window engine 105 / TV 106; matched 105; coverage 99.1%)
    - count delta: `0.9434%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.94%
- **vectorbt** ⏳ not told, see summary.md

### 044-oca-multi-bracket-isolation-01  *(corpus, profile: strict)*

- TV closed trades: **1244**
- **PineForge** 🟢 **excellent**  (emitted 1250; in window engine 622 / TV 622; matched 622; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1250; in window engine 622 / TV 622; matched 622; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 045-oca-raw-strategy-order-reduce-01  *(corpus, profile: strict)*

- TV closed trades: **366**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 046-order-close-immediate-vs-next-bar-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 047-order-cross-exit-close-same-pass-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 048-order-deferred-flip-guaranteed-gap-stops-01  *(corpus, profile: strict)*

- TV closed trades: **792**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 792 / TV 792; matched 792; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 792 / TV 792; matched 792; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 049-order-dual-four-bar-stop-no-close-01  *(corpus, profile: strict)*

- TV closed trades: **366**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 050-order-dual-stop-open-low-first-path-01  *(corpus, profile: strict)*

- TV closed trades: **189**
- **PineForge** 🟢 **excellent**  (emitted 213; in window engine 189 / TV 189; matched 189; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 213; in window engine 189 / TV 189; matched 189; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 051-order-dual-stop-source-order-short-first-01  *(corpus, profile: strict)*

- TV closed trades: **365**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 365 / TV 365; matched 365; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 399; in window engine 365 / TV 365; matched 365; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 052-order-entry-implicit-reversal-exit-01  *(corpus, profile: strict)*

- TV closed trades: **1098**
- **PineForge** 🟢 **excellent**  (emitted 1200; in window engine 1098 / TV 1098; matched 1098; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1200; in window engine 1098 / TV 1098; matched 1098; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 053-order-flip-stop-no-paired-close-01  *(corpus, profile: strict)*

- TV closed trades: **724**
- **PineForge** 🟢 **excellent**  (emitted 730; in window engine 724 / TV 724; matched 724; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 730; in window engine 724 / TV 724; matched 724; coverage 100.0%)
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

- TV closed trades: **349**
- **PineForge** 🟢 **excellent**  (emitted 383; in window engine 349 / TV 349; matched 349; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 383; in window engine 349 / TV 349; matched 349; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 056-order-process-on-close-true-01  *(corpus, profile: strict)*

- TV closed trades: **857**
- **PineForge** 🟢 **excellent**  (emitted 864; in window engine 857 / TV 857; matched 857; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 864; in window engine 857 / TV 857; matched 857; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 057-order-same-id-market-entry-repeat-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 800; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 800; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 058-order-same-id-stop-after-flat-01  *(corpus, profile: strict)*

- TV closed trades: **703**
- **PineForge** 🟢 **excellent**  (emitted 770; in window engine 703 / TV 703; matched 703; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 770; in window engine 703 / TV 703; matched 703; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 059-order-stop-entry-cancel-opposite-01  *(corpus, profile: strict)*

- TV closed trades: **1739**
- **PineForge** 🟢 **excellent**  (emitted 1752; in window engine 1739 / TV 1739; matched 1739; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1752; in window engine 1739 / TV 1739; matched 1739; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 060-order-stop-entry-touch-boundary-01  *(corpus, profile: strict)*

- TV closed trades: **548**
- **PineForge** 🟢 **excellent**  (emitted 593; in window engine 548 / TV 548; matched 548; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 593; in window engine 548 / TV 548; matched 548; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 061-pyramid-deferred-flip-close-all-01  *(corpus, profile: strict)*

- TV closed trades: **2356**
- **PineForge** 🟢 **excellent**  (emitted 2375; in window engine 2356 / TV 2356; matched 2356; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 2374; in window engine 2355 / TV 2356; matched 2355; coverage 100.0%)
    - count delta: `0.0424%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.04%
- **vectorbt** ⏳ not told, see summary.md

### 062-pyramid-flip-stop-pyramiding-2-01  *(corpus, profile: strict)*

- TV closed trades: **843**
- **PineForge** 🟢 **excellent**  (emitted 852; in window engine 843 / TV 843; matched 843; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 852; in window engine 843 / TV 843; matched 843; coverage 100.0%)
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

- TV closed trades: **396**
- **PineForge** 🟢 **excellent**  (emitted 400; in window engine 396 / TV 396; matched 396; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 400; in window engine 396 / TV 396; matched 396; coverage 100.0%)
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

- TV closed trades: **496**
- **PineForge** 🟢 **excellent**  (emitted 534; in window engine 496 / TV 496; matched 496; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 534; in window engine 496 / TV 496; matched 496; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 069-ta-closedtrades-risk-introspection-01  *(corpus, profile: strict)*

- TV closed trades: **751**
- **PineForge** 🟢 **excellent**  (emitted 811; in window engine 751 / TV 751; matched 751; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 811; in window engine 751 / TV 751; matched 751; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 070-ta-cog-10-signal-cross-01  *(corpus, profile: strict)*

- TV closed trades: **5803**
- **PineForge** 🟢 **excellent**  (emitted 5853; in window engine 5803 / TV 5803; matched 5803; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 5853; in window engine 5803 / TV 5803; matched 5803; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 071-ta-dual-thrust-open-anchored-range-01  *(corpus, profile: strict)*

- TV closed trades: **2871**
- **PineForge** 🟢 **excellent**  (emitted 3080; in window engine 2871 / TV 2871; matched 2871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3080; in window engine 2871 / TV 2871; matched 2871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 072-ta-highestbars-lowestbars-breakout-01  *(corpus, profile: strict)*

- TV closed trades: **1587**
- **PineForge** 🟢 **strong**  (emitted 1719; in window engine 1592 / TV 1587; matched 1584; coverage 99.8%)
    - count delta: `0.6910%` (abs 11)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.69%
- **PyneCore** 🟢 **strong**  (emitted 1719; in window engine 1592 / TV 1587; matched 1584; coverage 99.8%)
    - count delta: `0.6910%` (abs 11)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.69%
- **vectorbt** ⏳ not told, see summary.md

### 073-ta-inside-bar-engulfing-01  *(corpus, profile: strict)*

- TV closed trades: **3614**
- **PineForge** 🟢 **excellent**  (emitted 3652; in window engine 3614 / TV 3614; matched 3614; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3652; in window engine 3614 / TV 3614; matched 3614; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 074-ta-macd-histogram-reversal-01  *(corpus, profile: strict)*

- TV closed trades: **2816**
- **PineForge** 🟢 **excellent**  (emitted 3030; in window engine 2816 / TV 2816; matched 2816; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3030; in window engine 2816 / TV 2816; matched 2816; coverage 100.0%)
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

- TV closed trades: **5296**
- **PineForge** 🟢 **excellent**  (emitted 5337; in window engine 5296 / TV 5296; matched 5296; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 5337; in window engine 5296 / TV 5296; matched 5296; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 077-ta-pivot-array-unshift-pop-01  *(corpus, profile: strict)*

- TV closed trades: **829**
- **PineForge** 🟢 **excellent**  (emitted 903; in window engine 829 / TV 829; matched 829; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 903; in window engine 829 / TV 829; matched 829; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 078-ta-pivot-atr-stop-target-01  *(corpus, profile: strict)*

- TV closed trades: **1620**
- **PineForge** 🟢 **excellent**  (emitted 1757; in window engine 1620 / TV 1620; matched 1620; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1757; in window engine 1620 / TV 1620; matched 1620; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 079-ta-pivot-confirmed-break-01  *(corpus, profile: strict)*

- TV closed trades: **1115**
- **PineForge** 🟢 **excellent**  (emitted 1128; in window engine 1115 / TV 1115; matched 1115; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1128; in window engine 1115 / TV 1115; matched 1115; coverage 100.0%)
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

- TV closed trades: **350**
- **PineForge** 🟢 **excellent**  (emitted 385; in window engine 350 / TV 350; matched 350; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 385; in window engine 350 / TV 350; matched 350; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 082-ta-rsi14-cross-50-01  *(corpus, profile: strict)*

- TV closed trades: **4690**
- **PineForge** 🟢 **excellent**  (emitted 4727; in window engine 4690 / TV 4690; matched 4690; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4727; in window engine 4690 / TV 4690; matched 4690; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 083-ta-rsi14-gt60-lt45-no-matrix-01  *(corpus, profile: strict)*

- TV closed trades: **785**
- **PineForge** 🟢 **excellent**  (emitted 792; in window engine 785 / TV 785; matched 785; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 792; in window engine 785 / TV 785; matched 785; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 084-ta-sar-flip-entry-01  *(corpus, profile: strict)*

- TV closed trades: **3082**
- **PineForge** 🟢 **excellent**  (emitted 3109; in window engine 3082 / TV 3082; matched 3082; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3109; in window engine 3082 / TV 3082; matched 3082; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 085-ta-stdev-sma-expansion-break-01  *(corpus, profile: strict)*

- TV closed trades: **878**
- **PineForge** 🟢 **excellent**  (emitted 886; in window engine 878 / TV 878; matched 878; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 886; in window engine 878 / TV 878; matched 878; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 086-ta-str-match-regex-filter-01  *(corpus, profile: strict)*

- TV closed trades: **1917**
- **PineForge** 🟢 **excellent**  (emitted 1936; in window engine 1917 / TV 1917; matched 1917; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟠 **weak**  (emitted 1529; in window engine 1512 / TV 1917; matched 948; coverage 49.5%)
    - count delta: `79.9687%` (abs 1533)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.5082%`
    - PnL   p90:   `241.3952%`
    - gates: count Δ 79.97%; exit p90 0.5082%; pnl p90 241.3952%; coverage 49.5%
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

- TV closed trades: **2576**
- **PineForge** 🟢 **excellent**  (emitted 2794; in window engine 2576 / TV 2576; matched 2576; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2794; in window engine 2576 / TV 2576; matched 2576; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 089-ta-wpr-14-bands-01  *(corpus, profile: strict)*

- TV closed trades: **1847**
- **PineForge** 🟢 **excellent**  (emitted 1864; in window engine 1847 / TV 1847; matched 1847; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1864; in window engine 1847 / TV 1847; matched 1847; coverage 100.0%)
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

- TV closed trades: **1635**
- **PineForge** 🟢 **excellent**  (emitted 1648; in window engine 1635 / TV 1635; matched 1635; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1648; in window engine 1635 / TV 1635; matched 1635; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 092-udt-method-extra-primitive-args-01  *(corpus, profile: strict)*

- TV closed trades: **2504**
- **PineForge** 🟢 **excellent**  (emitted 2525; in window engine 2504 / TV 2504; matched 2504; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2525; in window engine 2504 / TV 2504; matched 2504; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 093-udt-method-in-switch-arms-01  *(corpus, profile: strict)*

- TV closed trades: **402**
- **PineForge** 🟢 **excellent**  (emitted 405; in window engine 402 / TV 402; matched 402; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 405; in window engine 402 / TV 402; matched 402; coverage 100.0%)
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

- TV closed trades: **705**
- **PineForge** 🟢 **excellent**  (emitted 710; in window engine 705 / TV 705; matched 705; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 710; in window engine 705 / TV 705; matched 705; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 096-udt-method-tuple-return-destructure-01  *(corpus, profile: strict)*

- TV closed trades: **1095**
- **PineForge** 🟢 **excellent**  (emitted 1104; in window engine 1095 / TV 1095; matched 1095; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1104; in window engine 1095 / TV 1095; matched 1095; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 097-udt-method-udt-return-from-func-01  *(corpus, profile: strict)*

- TV closed trades: **132**
- **PineForge** 🟢 **excellent**  (emitted 136; in window engine 132 / TV 132; matched 132; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 136; in window engine 132 / TV 132; matched 132; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⏳ not told, see summary.md

### 098-udt-method-var-instance-streak-01  *(corpus, profile: strict)*

- TV closed trades: **1007**
- **PineForge** 🟢 **excellent**  (emitted 1017; in window engine 1007 / TV 1007; matched 1007; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1017; in window engine 1007 / TV 1007; matched 1007; coverage 100.0%)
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
