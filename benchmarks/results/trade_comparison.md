# Trade comparison


Each strategy runs through PineForge, PyneCore and (where a `strategy_vbt.py` port exists) vectorbt on the same 53,929-bar Binance ETH/USDT-USDT 15m feed and is graded against its TradingView tape by the canonical corpus rubric, `scripts/verify_corpus.py::analyze_strategy` (align-then-trim common window, fragment consolidation, range-end mark pairing, exact-count and ≥99% coverage gates for *excellent*, prices within half a tick, sizes within half a step, `inputs.json` overrides). PineTS runs only the canonical indicator script here and is excluded.

### 001-analyzer-anvil-percent-costs-01  *(corpus, profile: strict)*

- TV closed trades: **325**
- **PineForge** 🟠 **weak**  (emitted 325; in window engine 325 / TV 325; matched 325; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.7617%`
    - gates: pnl p90 0.7617%; other sizes 325
- **PyneCore** 🟠 **weak**  (emitted 450; in window engine 325 / TV 325; matched 325; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.7961%`
    - gates: pnl p90 0.7961%; other sizes 325
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 002-analyzer-parity-percent-of-equity-sizing-01  *(corpus, profile: strict)*

- TV closed trades: **57**
- **PineForge** 🟠 **weak**  (emitted 57; in window engine 57 / TV 57; matched 57; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `2.0453%`
    - gates: pnl p90 2.0453%; other sizes 57
- **PyneCore** 🟠 **weak**  (emitted 81; in window engine 57 / TV 57; matched 57; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `2.0453%`
    - gates: pnl p90 2.0453%; other sizes 57
- **vectorbt** 🟠 **weak**  (emitted 81; in window engine 57 / TV 57; matched 57; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `2.0450%`
    - gates: pnl p90 2.0450%; other sizes 57

### 003-array-atlas-momentum-rotation-01  *(corpus, profile: strict)*

- TV closed trades: **930**
- **PineForge** 🟠 **weak**  (emitted 930; in window engine 930 / TV 930; matched 930; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `1.9253%`
    - gates: pnl p90 1.9253%; other sizes 930
- **PyneCore** 🟠 **weak**  (emitted 1301; in window engine 930 / TV 930; matched 930; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `1.9647%`
    - gates: pnl p90 1.9647%; other sizes 930
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 004-barstate-isconfirmed-magnifier-off-01b  *(corpus, profile: strict)*

- TV closed trades: **876**
- **PineForge** 🟢 **excellent**  (emitted 876; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1210; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **excellent**  (emitted 1210; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`

### 005-bracket-compass-partial-ladder-01  *(corpus, profile: strict)*

- TV closed trades: **836**
- **PineForge** 🟢 **excellent**  (emitted 836; in window engine 417 / TV 417; matched 417; coverage 99.8%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1166; in window engine 417 / TV 417; matched 417; coverage 99.8%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 006-bracket-exit-tp-sl-fixed-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟡 **moderate**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.1436%`
    - PnL   p90:   `26.3794%`
    - gates: exit p90 0.1436%; pnl p90 26.3794%

### 007-bracket-tp-sl-oca-reduce-isolate-01  *(corpus, profile: strict)*

- TV closed trades: **2256**
- **PineForge** 🟢 **excellent**  (emitted 2256; in window engine 2256 / TV 2256; matched 2256; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3120; in window engine 2256 / TV 2256; matched 2256; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **strong**  (emitted 2989; in window engine 2165 / TV 2256; matched 2165; coverage 96.0%)
    - count delta: `4.0337%` (abs 91)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 4.03%; coverage 96.0%; distinct-entry multiplicity Δ 91

### 008-bracket-trail-points-no-offset-explicit-01  *(corpus, profile: production)*

- TV closed trades: **788**
- **PineForge** 🟢 **excellent**  (emitted 788; in window engine 788 / TV 788; matched 788; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1109; in window engine 788 / TV 788; matched 788; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟠 **weak**  (emitted 53; in window engine 40 / TV 749; matched 40; coverage 5.1%)
    - count delta: `94.6595%` (abs 709)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.5307%`
    - PnL   p90:   `15561.2500%`
    - gates: count Δ 94.66%; exit p90 0.5307%; pnl p90 15561.2500%; coverage 5.1%

### 009-bracket-trail-points-with-offset-only-01  *(corpus, profile: production)*

- TV closed trades: **774**
- **PineForge** 🟢 **excellent**  (emitted 774; in window engine 774 / TV 774; matched 774; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1090; in window engine 774 / TV 774; matched 774; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 010-cap-gatekeeper-intraday-risk-01  *(corpus, profile: strict)*

- TV closed trades: **302**
- **PineForge** 🟢 **excellent**  (emitted 302; in window engine 302 / TV 302; matched 302; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 418; in window engine 302 / TV 302; matched 302; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 011-composite-4emarsi-rsi-pullback-latch-01  *(corpus, profile: strict)*

- TV closed trades: **822**
- **PineForge** 🟢 **excellent**  (emitted 821; in window engine 821 / TV 821; matched 821; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1159; in window engine 821 / TV 821; matched 821; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **excellent**  (emitted 1159; in window engine 821 / TV 821; matched 821; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`

### 012-composite-boscurv-integration-01  *(corpus, profile: strict)*

- TV closed trades: **1032**
- **PineForge** 🟢 **excellent**  (emitted 1032; in window engine 1032 / TV 1032; matched 1032; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1433; in window engine 1032 / TV 1032; matched 1032; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 013-composite-boscurv-pivot-bos-trigger-01  *(corpus, profile: strict)*

- TV closed trades: **912**
- **PineForge** 🟢 **excellent**  (emitted 911; in window engine 911 / TV 911; matched 911; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1246; in window engine 911 / TV 911; matched 911; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 014-composite-ies-adx-regime-classify-01  *(corpus, profile: strict)*

- TV closed trades: **687**
- **PineForge** 🟢 **strong**  (emitted 688; in window engine 688 / TV 687; matched 687; coverage 100.0%)
    - count delta: `0.1453%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.15%
- **PyneCore** 🟢 **strong**  (emitted 941; in window engine 688 / TV 687; matched 687; coverage 100.0%)
    - count delta: `0.1453%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.15%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 015-composite-ies-cooldown-daily-cap-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 732; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1013; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 016-composite-kanuck-calc-on-every-tick-01  *(corpus, profile: strict)*

- TV closed trades: **362**
- **PineForge** 🟢 **excellent**  (emitted 362; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 508; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 017-composite-kkb-ema-atr-breakout-band-01  *(corpus, profile: strict)*

- TV closed trades: **647**
- **PineForge** 🟢 **excellent**  (emitted 647; in window engine 647 / TV 647; matched 647; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 939; in window engine 647 / TV 647; matched 647; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 018-composite-kkb-kalman-filter-1d-01  *(corpus, profile: strict)*

- TV closed trades: **5525**
- **PineForge** 🟢 **excellent**  (emitted 5525; in window engine 5525 / TV 5525; matched 5525; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 7639; in window engine 5525 / TV 5525; matched 5525; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 019-composite-kkb-margin-100-pct-01  *(corpus, profile: strict)*

- TV closed trades: **2542**
- **PineForge** 🟢 **excellent**  (emitted 2542; in window engine 2542 / TV 2542; matched 2542; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3531; in window engine 2542 / TV 2542; matched 2542; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 020-composite-marketshift-pivot-state-machine-01  *(corpus, profile: strict)*

- TV closed trades: **912**
- **PineForge** 🟢 **excellent**  (emitted 911; in window engine 911 / TV 911; matched 911; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1246; in window engine 911 / TV 911; matched 911; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 021-composite-scalping-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3121**
- **PineForge** 🟢 **excellent**  (emitted 3121; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4352; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟡 **moderate**  (emitted 4355; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.4056%`
    - PnL   p90:   `99.2068%`
    - gates: exit p90 0.4056%; pnl p90 99.2068%

### 022-composite-trendmaster-line-new-projection-01  *(corpus, profile: strict)*

- TV closed trades: **1602**
- **PineForge** 🟢 **excellent**  (emitted 1603; in window engine 1601 / TV 1601; matched 1601; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2234; in window engine 1601 / TV 1601; matched 1601; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 023-composite-trendmaster-three-tier-ema-state-01  *(corpus, profile: strict)*

- TV closed trades: **225**
- **PineForge** 🟢 **strong**  (emitted 222; in window engine 221 / TV 221; matched 221; coverage 98.2%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: coverage 98.2%
- **PyneCore** 🟢 **strong**  (emitted 312; in window engine 221 / TV 221; matched 221; coverage 98.2%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: coverage 98.2%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 024-composite-trendmaster-trend-momentum-structure-gate-01  *(corpus, profile: strict)*

- TV closed trades: **363**
- **PineForge** 🟢 **excellent**  (emitted 362; in window engine 362 / TV 362; matched 362; coverage 99.7%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 533; in window engine 362 / TV 362; matched 362; coverage 99.7%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 025-composite-vcp-rsi-smooth-divergence-01  *(corpus, profile: strict)*

- TV closed trades: **143**
- **PineForge** 🟢 **excellent**  (emitted 143; in window engine 143 / TV 143; matched 143; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 214; in window engine 143 / TV 143; matched 143; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 026-composite-vcp-vol-zscore-anomaly-01  *(corpus, profile: strict)*

- TV closed trades: **594**
- **PineForge** 🟢 **excellent**  (emitted 594; in window engine 594 / TV 594; matched 594; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 831; in window engine 594 / TV 594; matched 594; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 027-composite-wunderscalper-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3121**
- **PineForge** 🟢 **excellent**  (emitted 3121; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4352; in window engine 3121 / TV 3121; matched 3121; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 028-drawing-line-level-breakout  *(corpus, profile: strict)*

- TV closed trades: **2285**
- **PineForge** 🟢 **excellent**  (emitted 2285; in window engine 2285 / TV 2285; matched 2285; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3173; in window engine 2285 / TV 2285; matched 2285; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 029-drawing-visual-noise-geometry  *(corpus, profile: strict)*

- TV closed trades: **2991**
- **PineForge** 🟢 **excellent**  (emitted 2991; in window engine 2991 / TV 2991; matched 2991; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4210; in window engine 2991 / TV 2991; matched 2991; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 030-input-source-subscript-hl2-01  *(corpus, profile: strict)*

- TV closed trades: **16472**
- **PineForge** 🟢 **excellent**  (emitted 16472; in window engine 16472 / TV 16472; matched 16472; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 23164; in window engine 16472 / TV 16472; matched 16472; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 031-magnifier-tick-dist-volume-weighted-on-01  *(corpus, profile: strict)*

- TV closed trades: **876**
- **PineForge** 🟢 **excellent**  (emitted 876; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1210; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟡 **moderate**  (emitted 1210; in window engine 876 / TV 876; matched 876; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `1.8200%`
    - PnL   p90:   `3344.3878%`
    - gates: exit p90 1.8200%; pnl p90 3344.3878%

### 032-map-mosaic-regime-weight-01  *(corpus, profile: strict)*

- TV closed trades: **836**
- **PineForge** 🟠 **weak**  (emitted 836; in window engine 836 / TV 836; matched 836; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.2083%`
    - gates: pnl p90 0.2083%; other sizes 836
- **PyneCore** 🟠 **weak**  (emitted 1161; in window engine 836 / TV 836; matched 836; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.2618%`
    - gates: pnl p90 0.2618%; other sizes 836
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 033-math-kiln-power-efficiency-01  *(corpus, profile: strict)*

- TV closed trades: **28**
- **PineForge** 🟢 **excellent**  (emitted 28; in window engine 28 / TV 28; matched 28; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 40; in window engine 28 / TV 28; matched 28; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 034-matrix-bool-mask-transpose-roundtrip-01  *(corpus, profile: strict)*

- TV closed trades: **779**
- **PineForge** 🟡 **moderate**  (emitted 790; in window engine 787 / TV 776; matched 746; coverage 95.8%)
    - count delta: `9.0216%` (abs 71)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 9.02%; coverage 95.8%
- **PyneCore** 🟡 **moderate**  (emitted 1078; in window engine 787 / TV 776; matched 746; coverage 95.8%)
    - count delta: `9.0216%` (abs 71)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 9.02%; coverage 95.8%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 035-matrix-cadence-transpose-pairs-01  *(corpus, profile: strict)*

- TV closed trades: **2358**
- **PineForge** 🟢 **excellent**  (emitted 2358; in window engine 2358 / TV 2358; matched 2358; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3317; in window engine 2358 / TV 2358; matched 2358; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 036-matrix-eigen-covariance-01  *(corpus, profile: strict)*

- TV closed trades: **542**
- **PineForge** 🟢 **excellent**  (emitted 541; in window engine 541 / TV 541; matched 541; coverage 99.8%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 766; in window engine 541 / TV 541; matched 541; coverage 99.8%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 037-mtf-daily-array-median-percentrank-01  *(corpus, profile: strict)*

- TV closed trades: **386**
- **PineForge** 🟢 **excellent**  (emitted 386; in window engine 386 / TV 386; matched 386; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 557; in window engine 386 / TV 386; matched 386; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 038-mtf-dual-tf-60-240-rising-01  *(corpus, profile: strict)*

- TV closed trades: **804**
- **PineForge** 🟢 **excellent**  (emitted 804; in window engine 804 / TV 804; matched 804; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1106; in window engine 804 / TV 804; matched 804; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 039-mtf-htf-60-close-change-baseline-01  *(corpus, profile: strict)*

- TV closed trades: **9451**
- **PineForge** 🟢 **excellent**  (emitted 9451; in window engine 9451 / TV 9451; matched 9451; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 13475; in window engine 9451 / TV 9451; matched 9451; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 040-mtf-htf-weekly-sma-cross-01  *(corpus, profile: strict)*

- TV closed trades: **102**
- **PineForge** 🟢 **excellent**  (emitted 102; in window engine 102 / TV 102; matched 102; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 112; in window engine 102 / TV 102; matched 102; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 041-mtf-orbit-trend-01  *(corpus, profile: strict)*

- TV closed trades: **289**
- **PineForge** 🟠 **weak**  (emitted 289; in window engine 287 / TV 287; matched 287; coverage 99.3%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.9077%`
    - gates: pnl p90 0.9077%; other sizes 287
- **PyneCore** 🟠 **weak**  (emitted 403; in window engine 287 / TV 287; matched 287; coverage 99.3%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.9519%`
    - gates: pnl p90 0.9519%; other sizes 287
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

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
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 043-na-deep-history-int-na-01  *(corpus, profile: strict)*

- TV closed trades: **105**
- **PineForge** 🟢 **strong**  (emitted 106; in window engine 106 / TV 105; matched 105; coverage 100.0%)
    - count delta: `0.9434%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.94%
- **PyneCore** 🟢 **strong**  (emitted 146; in window engine 106 / TV 105; matched 105; coverage 100.0%)
    - count delta: `0.9434%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.94%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 044-oca-multi-bracket-isolation-01  *(corpus, profile: strict)*

- TV closed trades: **1250**
- **PineForge** 🟢 **excellent**  (emitted 1250; in window engine 625 / TV 625; matched 625; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1724; in window engine 625 / TV 625; matched 625; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟠 **weak**  (emitted 1763; in window engine 713 / TV 625; matched 625; coverage 100.0%)
    - count delta: `12.3422%` (abs 88)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.6354%`
    - PnL   p90:   `138.6751%`
    - gates: count Δ 12.34%; exit p90 0.6354%; pnl p90 138.6751%; other sizes 71

### 045-oca-raw-strategy-order-reduce-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0005%`
    - PnL   p90:   `0.1267%`
    - gates: exit p90 0.0005%; pnl p90 0.1267%
- **vectorbt** 🟢 **strong**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0003%`
    - PnL   p90:   `0.0835%`
    - gates: exit p90 0.0003%; pnl p90 0.0835%

### 046-order-close-immediate-vs-next-bar-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 798; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 047-order-cross-exit-close-same-pass-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 798; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 048-order-deferred-flip-guaranteed-gap-stops-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 798; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟠 **weak**  (emitted 1124; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `92.3077%`
    - gates: pnl p90 92.3077%; other sizes 741

### 049-order-dual-four-bar-stop-no-close-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 050-order-dual-stop-open-low-first-path-01  *(corpus, profile: strict)*

- TV closed trades: **213**
- **PineForge** 🟢 **excellent**  (emitted 213; in window engine 213 / TV 213; matched 213; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 296; in window engine 213 / TV 213; matched 213; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 051-order-dual-stop-source-order-short-first-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 561; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 052-order-entry-implicit-reversal-exit-01  *(corpus, profile: strict)*

- TV closed trades: **1197**
- **PineForge** 🟢 **excellent**  (emitted 1197; in window engine 1197 / TV 1197; matched 1197; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1686; in window engine 1197 / TV 1197; matched 1197; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 053-order-flip-stop-no-paired-close-01  *(corpus, profile: strict)*

- TV closed trades: **729**
- **PineForge** 🟢 **excellent**  (emitted 728; in window engine 728 / TV 728; matched 728; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1032; in window engine 728 / TV 728; matched 728; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 054-order-keystone-limit-replace-01  *(corpus, profile: strict)*

- TV closed trades: **686**
- **PineForge** 🟠 **weak**  (emitted 686; in window engine 686 / TV 686; matched 686; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `2.4169%`
    - gates: pnl p90 2.4169%; other sizes 686
- **PyneCore** 🟠 **weak**  (emitted 938; in window engine 686 / TV 686; matched 686; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `2.4713%`
    - gates: pnl p90 2.4713%; other sizes 686
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 055-order-one-side-four-bar-far-opposite-01  *(corpus, profile: strict)*

- TV closed trades: **382**
- **PineForge** 🟢 **excellent**  (emitted 382; in window engine 382 / TV 382; matched 382; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 539; in window engine 382 / TV 382; matched 382; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 056-order-process-on-close-true-01  *(corpus, profile: strict)*

- TV closed trades: **862**
- **PineForge** 🟢 **excellent**  (emitted 862; in window engine 862 / TV 862; matched 862; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1194; in window engine 862 / TV 862; matched 862; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 057-order-same-id-market-entry-repeat-01  *(corpus, profile: strict)*

- TV closed trades: **798**
- **PineForge** 🟢 **excellent**  (emitted 798; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 798 / TV 798; matched 798; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 058-order-same-id-stop-after-flat-01  *(corpus, profile: strict)*

- TV closed trades: **768**
- **PineForge** 🟢 **excellent**  (emitted 768; in window engine 768 / TV 768; matched 768; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1080; in window engine 768 / TV 768; matched 768; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 059-order-stop-entry-cancel-opposite-01  *(corpus, profile: strict)*

- TV closed trades: **1747**
- **PineForge** 🟢 **strong**  (emitted 1748; in window engine 1745 / TV 1745; matched 1745; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 11
- **PyneCore** 🟢 **strong**  (emitted 2407; in window engine 1745 / TV 1745; matched 1745; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 11
- **vectorbt** 🟠 **weak**  (emitted 2410; in window engine 1745 / TV 1745; matched 1745; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0818%`
    - PnL   p90:   `90.0000%`
    - gates: exit p90 0.0818%; pnl p90 90.0000%; other sizes 1397

### 060-order-stop-entry-touch-boundary-01  *(corpus, profile: strict)*

- TV closed trades: **593**
- **PineForge** 🟢 **excellent**  (emitted 593; in window engine 593 / TV 593; matched 593; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 840; in window engine 593 / TV 593; matched 593; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 061-pyramid-deferred-flip-close-all-01  *(corpus, profile: strict)*

- TV closed trades: **2371**
- **PineForge** 🟢 **excellent**  (emitted 2371; in window engine 2371 / TV 2371; matched 2371; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 3282; in window engine 2370 / TV 2371; matched 2370; coverage 100.0%)
    - count delta: `0.0422%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.04%
- **vectorbt** ⚪ n/a — no vectorbt_trades.csv

### 062-pyramid-flip-stop-pyramiding-2-01  *(corpus, profile: strict)*

- TV closed trades: **849**
- **PineForge** 🟢 **excellent**  (emitted 846; in window engine 846 / TV 846; matched 846; coverage 99.6%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1195; in window engine 846 / TV 846; matched 846; coverage 99.6%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 063-session-borough-new-york-01  *(corpus, profile: strict)*

- TV closed trades: **159**
- **PineForge** 🟢 **excellent**  (emitted 159; in window engine 159 / TV 159; matched 159; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 229; in window engine 159 / TV 159; matched 159; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 064-session-ny-spring-forward-dst-01  *(corpus, profile: strict)*

- TV closed trades: **399**
- **PineForge** 🟢 **excellent**  (emitted 399; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **excellent**  (emitted 562; in window engine 399 / TV 399; matched 399; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`

### 065-stats-ledger-outcome-throttle-01  *(corpus, profile: strict)*

- TV closed trades: **425**
- **PineForge** 🟢 **strong**  (emitted 425; in window engine 425 / TV 425; matched 425; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 1
- **PyneCore** 🟢 **strong**  (emitted 585; in window engine 425 / TV 425; matched 425; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 1
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 066-syntax-glyph-string-regex-01  *(corpus, profile: strict)*

- TV closed trades: **271**
- **PineForge** 🟢 **excellent**  (emitted 271; in window engine 271 / TV 271; matched 271; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 388; in window engine 271 / TV 271; matched 271; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 067-ta-aperture-cog-linreg-01  *(corpus, profile: strict)*

- TV closed trades: **530**
- **PineForge** 🟢 **excellent**  (emitted 530; in window engine 530 / TV 530; matched 530; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 746; in window engine 530 / TV 530; matched 530; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 068-ta-bb-rsi-mean-reversion-01  *(corpus, profile: strict)*

- TV closed trades: **532**
- **PineForge** 🟢 **excellent**  (emitted 532; in window engine 532 / TV 532; matched 532; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 765; in window engine 532 / TV 532; matched 532; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 069-ta-closedtrades-risk-introspection-01  *(corpus, profile: strict)*

- TV closed trades: **807**
- **PineForge** 🟢 **strong**  (emitted 807; in window engine 807 / TV 807; matched 807; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 2
- **PyneCore** 🟢 **strong**  (emitted 1143; in window engine 807 / TV 807; matched 807; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 2
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 070-ta-cog-10-signal-cross-01  *(corpus, profile: strict)*

- TV closed trades: **5846**
- **PineForge** 🟢 **excellent**  (emitted 5846; in window engine 5846 / TV 5846; matched 5846; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 8287; in window engine 5846 / TV 5846; matched 5846; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 071-ta-dual-thrust-open-anchored-range-01  *(corpus, profile: strict)*

- TV closed trades: **3079**
- **PineForge** 🟢 **excellent**  (emitted 3080; in window engine 3079 / TV 3079; matched 3079; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4329; in window engine 3079 / TV 3079; matched 3079; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 072-ta-highestbars-lowestbars-breakout-01  *(corpus, profile: strict)*

- TV closed trades: **1715**
- **PineForge** 🟢 **excellent**  (emitted 1715; in window engine 1714 / TV 1714; matched 1714; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 2448; in window engine 1708 / TV 1714; matched 1703; coverage 99.3%)
    - count delta: `0.9335%` (abs 16)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.93%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 073-ta-inside-bar-engulfing-01  *(corpus, profile: strict)*

- TV closed trades: **3645**
- **PineForge** 🟢 **excellent**  (emitted 3644; in window engine 3644 / TV 3644; matched 3644; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4896; in window engine 3644 / TV 3644; matched 3644; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 074-ta-macd-histogram-reversal-01  *(corpus, profile: strict)*

- TV closed trades: **3027**
- **PineForge** 🟢 **excellent**  (emitted 3027; in window engine 3026 / TV 3026; matched 3026; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4318; in window engine 3026 / TV 3026; matched 3026; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 075-ta-mantle-keltner-regime-01  *(corpus, profile: strict)*

- TV closed trades: **379**
- **PineForge** 🟢 **excellent**  (emitted 379; in window engine 379 / TV 379; matched 379; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 540; in window engine 379 / TV 379; matched 379; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 076-ta-obv-ema-cross-01  *(corpus, profile: strict)*

- TV closed trades: **5330**
- **PineForge** 🟢 **excellent**  (emitted 5330; in window engine 5330 / TV 5330; matched 5330; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 7439; in window engine 5330 / TV 5330; matched 5330; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 077-ta-pivot-array-unshift-pop-01  *(corpus, profile: strict)*

- TV closed trades: **899**
- **PineForge** 🟢 **excellent**  (emitted 899; in window engine 899 / TV 899; matched 899; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1247; in window engine 899 / TV 899; matched 899; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 078-ta-pivot-atr-stop-target-01  *(corpus, profile: strict)*

- TV closed trades: **1753**
- **PineForge** 🟢 **excellent**  (emitted 1753; in window engine 1753 / TV 1753; matched 1753; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2474; in window engine 1753 / TV 1753; matched 1753; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 079-ta-pivot-confirmed-break-01  *(corpus, profile: strict)*

- TV closed trades: **1124**
- **PineForge** 🟢 **excellent**  (emitted 1124; in window engine 1124 / TV 1124; matched 1124; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1544; in window engine 1124 / TV 1124; matched 1124; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 080-ta-plumbline-pvt-vwma-01  *(corpus, profile: strict)*

- TV closed trades: **1371**
- **PineForge** 🟢 **strong**  (emitted 1371; in window engine 1371 / TV 1371; matched 1370; coverage 99.9%)
    - count delta: `0.1459%` (abs 2)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.15%
- **PyneCore** 🟢 **strong**  (emitted 1896; in window engine 1371 / TV 1371; matched 1370; coverage 99.9%)
    - count delta: `0.1459%` (abs 2)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.15%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 081-ta-rsi-bb-self-bands-01  *(corpus, profile: strict)*

- TV closed trades: **385**
- **PineForge** 🟢 **excellent**  (emitted 385; in window engine 385 / TV 385; matched 385; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 532; in window engine 385 / TV 385; matched 385; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 082-ta-rsi14-cross-50-01  *(corpus, profile: strict)*

- TV closed trades: **4720**
- **PineForge** 🟢 **excellent**  (emitted 4720; in window engine 4720 / TV 4720; matched 4720; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 6507; in window engine 4720 / TV 4720; matched 4720; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 083-ta-rsi14-gt60-lt45-no-matrix-01  *(corpus, profile: strict)*

- TV closed trades: **790**
- **PineForge** 🟢 **excellent**  (emitted 790; in window engine 790 / TV 790; matched 790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1086; in window engine 790 / TV 790; matched 790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 084-ta-sar-flip-entry-01  *(corpus, profile: strict)*

- TV closed trades: **3104**
- **PineForge** 🟢 **excellent**  (emitted 3104; in window engine 3104 / TV 3104; matched 3104; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4425; in window engine 3104 / TV 3104; matched 3104; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 085-ta-stdev-sma-expansion-break-01  *(corpus, profile: strict)*

- TV closed trades: **882**
- **PineForge** 🟢 **excellent**  (emitted 881; in window engine 881 / TV 881; matched 881; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1241; in window engine 881 / TV 881; matched 881; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 086-ta-str-match-regex-filter-01  *(corpus, profile: strict)*

- TV closed trades: **1934**
- **PineForge** 🟢 **excellent**  (emitted 1935; in window engine 1933 / TV 1933; matched 1933; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟠 **weak**  (emitted 2160; in window engine 1529 / TV 1934; matched 962; coverage 49.7%)
    - count delta: `79.5760%` (abs 1539)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.5107%`
    - PnL   p90:   `241.5873%`
    - gates: count Δ 79.58%; exit p90 0.5107%; pnl p90 241.5873%; coverage 49.7%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 087-ta-torque-tsi-signal-01  *(corpus, profile: strict)*

- TV closed trades: **402**
- **PineForge** 🟢 **excellent**  (emitted 402; in window engine 402 / TV 402; matched 402; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 576; in window engine 402 / TV 402; matched 402; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 088-ta-vwma-vs-sma-divergence-01  *(corpus, profile: strict)*

- TV closed trades: **2790**
- **PineForge** 🟢 **excellent**  (emitted 2790; in window engine 2790 / TV 2790; matched 2790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3972; in window engine 2790 / TV 2790; matched 2790; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 089-ta-wpr-14-bands-01  *(corpus, profile: strict)*

- TV closed trades: **1860**
- **PineForge** 🟢 **excellent**  (emitted 1860; in window engine 1860 / TV 1860; matched 1860; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2624; in window engine 1860 / TV 1860; matched 1860; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 090-ta-zenith-rci-wpr-01  *(corpus, profile: strict)*

- TV closed trades: **949**
- **PineForge** 🟢 **excellent**  (emitted 949; in window engine 949 / TV 949; matched 949; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1329; in window engine 949 / TV 949; matched 949; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 091-udt-method-drives-strategy-entry-01  *(corpus, profile: strict)*

- TV closed trades: **1645**
- **PineForge** 🟢 **excellent**  (emitted 1645; in window engine 1645 / TV 1645; matched 1645; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2271; in window engine 1645 / TV 1645; matched 1645; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 092-udt-method-extra-primitive-args-01  *(corpus, profile: strict)*

- TV closed trades: **2522**
- **PineForge** 🟢 **excellent**  (emitted 2522; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3504; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 093-udt-method-in-switch-arms-01  *(corpus, profile: strict)*

- TV closed trades: **404**
- **PineForge** 🟢 **excellent**  (emitted 404; in window engine 404 / TV 404; matched 404; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 583; in window engine 404 / TV 404; matched 404; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 094-udt-method-in-while-loop-01  *(corpus, profile: strict)*

- TV closed trades: **306**
- **PineForge** 🟢 **excellent**  (emitted 306; in window engine 306 / TV 306; matched 306; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 423; in window engine 306 / TV 306; matched 306; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 095-udt-method-reads-strategy-state-01  *(corpus, profile: strict)*

- TV closed trades: **708**
- **PineForge** 🟢 **excellent**  (emitted 708; in window engine 708 / TV 708; matched 708; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 982; in window engine 708 / TV 708; matched 708; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 096-udt-method-tuple-return-destructure-01  *(corpus, profile: strict)*

- TV closed trades: **1101**
- **PineForge** 🟢 **excellent**  (emitted 1101; in window engine 1100 / TV 1100; matched 1100; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1541; in window engine 1100 / TV 1100; matched 1100; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 097-udt-method-udt-return-from-func-01  *(corpus, profile: strict)*

- TV closed trades: **134**
- **PineForge** 🟢 **excellent**  (emitted 134; in window engine 134 / TV 134; matched 134; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 192; in window engine 134 / TV 134; matched 134; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 098-udt-method-var-instance-streak-01  *(corpus, profile: strict)*

- TV closed trades: **1013**
- **PineForge** 🟢 **excellent**  (emitted 1013; in window engine 1013 / TV 1013; matched 1013; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1469; in window engine 1013 / TV 1013; matched 1013; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 099-udt-tessellate-tuple-method-01  *(corpus, profile: strict)*

- TV closed trades: **426**
- **PineForge** 🟢 **excellent**  (emitted 426; in window engine 426 / TV 426; matched 426; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 606; in window engine 426 / TV 426; matched 426; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 100-vwap-bands-mean-reversion-2sigma-01  *(corpus, profile: strict)*

- TV closed trades: **241**
- **PineForge** 🟢 **excellent**  (emitted 241; in window engine 241 / TV 241; matched 241; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 354; in window engine 241 / TV 241; matched 241; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port
