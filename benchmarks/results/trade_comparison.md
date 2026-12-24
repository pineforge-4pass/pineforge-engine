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

- TV closed trades: **871**
- **PineForge** 🟢 **excellent**  (emitted 871; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1210; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **excellent**  (emitted 1210; in window engine 871 / TV 871; matched 871; coverage 100.0%)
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

- TV closed trades: **366**
- **PineForge** 🟢 **excellent**  (emitted 366; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 562; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟡 **moderate**  (emitted 562; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.1584%`
    - PnL   p90:   `28.4827%`
    - gates: exit p90 0.1584%; pnl p90 28.4827%

### 007-bracket-tp-sl-oca-reduce-isolate-01  *(corpus, profile: strict)*

- TV closed trades: **2240**
- **PineForge** 🟢 **excellent**  (emitted 2240; in window engine 2240 / TV 2240; matched 2240; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 3120; in window engine 2240 / TV 2240; matched 2240; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: distinct-entry multiplicity Δ 90
- **vectorbt** 🟢 **strong**  (emitted 2989; in window engine 2150 / TV 2240; matched 2150; coverage 96.0%)
    - count delta: `4.0179%` (abs 90)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 4.02%; coverage 96.0%; distinct-entry multiplicity Δ 90

### 008-bracket-trail-points-no-offset-explicit-01  *(corpus, profile: production)*

- TV closed trades: **782**
- **PineForge** 🟢 **excellent**  (emitted 782; in window engine 782 / TV 782; matched 782; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1109; in window engine 782 / TV 782; matched 782; coverage 100.0%)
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

- TV closed trades: **710**
- **PineForge** 🟢 **excellent**  (emitted 710; in window engine 710 / TV 710; matched 710; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1090; in window engine 710 / TV 710; matched 710; coverage 100.0%)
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

- TV closed trades: **816**
- **PineForge** 🟢 **excellent**  (emitted 815; in window engine 815 / TV 815; matched 815; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1159; in window engine 815 / TV 815; matched 815; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **excellent**  (emitted 1159; in window engine 815 / TV 815; matched 815; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`

### 012-composite-boscurv-integration-01  *(corpus, profile: strict)*

- TV closed trades: **1026**
- **PineForge** 🟢 **excellent**  (emitted 1026; in window engine 1026 / TV 1026; matched 1026; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1433; in window engine 1026 / TV 1026; matched 1026; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 013-composite-boscurv-pivot-bos-trigger-01  *(corpus, profile: strict)*

- TV closed trades: **906**
- **PineForge** 🟢 **excellent**  (emitted 905; in window engine 905 / TV 905; matched 905; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1246; in window engine 905 / TV 905; matched 905; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 014-composite-ies-adx-regime-classify-01  *(corpus, profile: strict)*

- TV closed trades: **682**
- **PineForge** 🟢 **strong**  (emitted 683; in window engine 683 / TV 682; matched 682; coverage 100.0%)
    - count delta: `0.1464%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.15%
- **PyneCore** 🟢 **strong**  (emitted 941; in window engine 683 / TV 682; matched 682; coverage 100.0%)
    - count delta: `0.1464%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.15%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 015-composite-ies-cooldown-daily-cap-01  *(corpus, profile: strict)*

- TV closed trades: **727**
- **PineForge** 🟢 **excellent**  (emitted 727; in window engine 727 / TV 727; matched 727; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1013; in window engine 727 / TV 727; matched 727; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 016-composite-kanuck-calc-on-every-tick-01  *(corpus, profile: strict)*

- TV closed trades: **361**
- **PineForge** 🟢 **excellent**  (emitted 361; in window engine 361 / TV 361; matched 361; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 508; in window engine 361 / TV 361; matched 361; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 017-composite-kkb-ema-atr-breakout-band-01  *(corpus, profile: strict)*

- TV closed trades: **641**
- **PineForge** 🟢 **excellent**  (emitted 641; in window engine 641 / TV 641; matched 641; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 939; in window engine 641 / TV 641; matched 641; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 018-composite-kkb-kalman-filter-1d-01  *(corpus, profile: strict)*

- TV closed trades: **5487**
- **PineForge** 🟢 **excellent**  (emitted 5487; in window engine 5487 / TV 5487; matched 5487; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 7639; in window engine 5487 / TV 5487; matched 5487; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 019-composite-kkb-margin-100-pct-01  *(corpus, profile: strict)*

- TV closed trades: **2522**
- **PineForge** 🟢 **excellent**  (emitted 2522; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3531; in window engine 2522 / TV 2522; matched 2522; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 020-composite-marketshift-pivot-state-machine-01  *(corpus, profile: strict)*

- TV closed trades: **906**
- **PineForge** 🟢 **excellent**  (emitted 905; in window engine 905 / TV 905; matched 905; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1246; in window engine 905 / TV 905; matched 905; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 021-composite-scalping-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3097**
- **PineForge** 🟢 **excellent**  (emitted 3097; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4352; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟡 **moderate**  (emitted 4355; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.4058%`
    - PnL   p90:   `99.2099%`
    - gates: exit p90 0.4058%; pnl p90 99.2099%

### 022-composite-trendmaster-line-new-projection-01  *(corpus, profile: strict)*

- TV closed trades: **1592**
- **PineForge** 🟢 **excellent**  (emitted 1593; in window engine 1591 / TV 1591; matched 1591; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2234; in window engine 1591 / TV 1591; matched 1591; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 023-composite-trendmaster-three-tier-ema-state-01  *(corpus, profile: strict)*

- TV closed trades: **224**
- **PineForge** 🟢 **strong**  (emitted 221; in window engine 220 / TV 220; matched 220; coverage 98.2%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: coverage 98.2%
- **PyneCore** 🟢 **strong**  (emitted 312; in window engine 220 / TV 220; matched 220; coverage 98.2%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: coverage 98.2%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 024-composite-trendmaster-trend-momentum-structure-gate-01  *(corpus, profile: strict)*

- TV closed trades: **362**
- **PineForge** 🟢 **excellent**  (emitted 361; in window engine 361 / TV 361; matched 361; coverage 99.7%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 533; in window engine 361 / TV 361; matched 361; coverage 99.7%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 025-composite-vcp-rsi-smooth-divergence-01  *(corpus, profile: strict)*

- TV closed trades: **142**
- **PineForge** 🟢 **excellent**  (emitted 142; in window engine 142 / TV 142; matched 142; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 214; in window engine 142 / TV 142; matched 142; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 026-composite-vcp-vol-zscore-anomaly-01  *(corpus, profile: strict)*

- TV closed trades: **591**
- **PineForge** 🟢 **excellent**  (emitted 591; in window engine 591 / TV 591; matched 591; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 831; in window engine 591 / TV 591; matched 591; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 027-composite-wunderscalper-integration-01  *(corpus, profile: strict)*

- TV closed trades: **3097**
- **PineForge** 🟢 **excellent**  (emitted 3097; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4352; in window engine 3097 / TV 3097; matched 3097; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 028-drawing-line-level-breakout  *(corpus, profile: strict)*

- TV closed trades: **2265**
- **PineForge** 🟢 **excellent**  (emitted 2265; in window engine 2265 / TV 2265; matched 2265; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3173; in window engine 2265 / TV 2265; matched 2265; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 029-drawing-visual-noise-geometry  *(corpus, profile: strict)*

- TV closed trades: **2969**
- **PineForge** 🟢 **excellent**  (emitted 2969; in window engine 2969 / TV 2969; matched 2969; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4210; in window engine 2969 / TV 2969; matched 2969; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 030-input-source-subscript-hl2-01  *(corpus, profile: strict)*

- TV closed trades: **16347**
- **PineForge** 🟢 **excellent**  (emitted 16347; in window engine 16347 / TV 16347; matched 16347; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 23164; in window engine 16347 / TV 16347; matched 16347; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 031-magnifier-tick-dist-volume-weighted-on-01  *(corpus, profile: strict)*

- TV closed trades: **871**
- **PineForge** 🟢 **excellent**  (emitted 871; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1210; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟡 **moderate**  (emitted 1210; in window engine 871 / TV 871; matched 871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `1.8304%`
    - PnL   p90:   `3330.6122%`
    - gates: exit p90 1.8304%; pnl p90 3330.6122%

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

- TV closed trades: **774**
- **PineForge** 🟡 **moderate**  (emitted 785; in window engine 782 / TV 771; matched 741; coverage 95.7%)
    - count delta: `9.0793%` (abs 71)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 9.08%; coverage 95.7%
- **PyneCore** 🟡 **moderate**  (emitted 1078; in window engine 782 / TV 771; matched 741; coverage 95.7%)
    - count delta: `9.0793%` (abs 71)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 9.08%; coverage 95.7%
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

- TV closed trades: **362**
- **PineForge** 🟢 **excellent**  (emitted 362; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 557; in window engine 362 / TV 362; matched 362; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 038-mtf-dual-tf-60-240-rising-01  *(corpus, profile: strict)*

- TV closed trades: **736**
- **PineForge** 🟢 **excellent**  (emitted 736; in window engine 736 / TV 736; matched 736; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1106; in window engine 736 / TV 736; matched 736; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 039-mtf-htf-60-close-change-baseline-01  *(corpus, profile: strict)*

- TV closed trades: **8779**
- **PineForge** 🟢 **excellent**  (emitted 8779; in window engine 8779 / TV 8779; matched 8779; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 13475; in window engine 8780 / TV 8779; matched 8779; coverage 100.0%)
    - count delta: `0.0114%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.01%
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

- TV closed trades: **24**
- **PineForge** 🟡 **moderate**  (emitted 23; in window engine 22 / TV 22; matched 22; coverage 91.7%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: coverage 91.7%
- **PyneCore** 🟡 **moderate**  (emitted 39; in window engine 22 / TV 22; matched 22; coverage 91.7%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: coverage 91.7%
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 043-na-deep-history-int-na-01  *(corpus, profile: strict)*

- TV closed trades: **106**
- **PineForge** 🟢 **excellent**  (emitted 106; in window engine 106 / TV 106; matched 106; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 146; in window engine 106 / TV 106; matched 106; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 044-oca-multi-bracket-isolation-01  *(corpus, profile: strict)*

- TV closed trades: **1244**
- **PineForge** 🟢 **excellent**  (emitted 1244; in window engine 622 / TV 622; matched 622; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1724; in window engine 622 / TV 622; matched 622; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟠 **weak**  (emitted 1763; in window engine 710 / TV 622; matched 622; coverage 100.0%)
    - count delta: `12.3944%` (abs 88)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.6360%`
    - PnL   p90:   `139.3178%`
    - gates: count Δ 12.39%; exit p90 0.6360%; pnl p90 139.3178%; other sizes 70

### 045-oca-raw-strategy-order-reduce-01  *(corpus, profile: strict)*

- TV closed trades: **366**
- **PineForge** 🟢 **excellent**  (emitted 366; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 562; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0005%`
    - PnL   p90:   `0.1280%`
    - gates: exit p90 0.0005%; pnl p90 0.1280%
- **vectorbt** 🟢 **strong**  (emitted 562; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0003%`
    - PnL   p90:   `0.0807%`
    - gates: exit p90 0.0003%; pnl p90 0.0807%

### 046-order-close-immediate-vs-next-bar-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 732; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 047-order-cross-exit-close-same-pass-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 732; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 048-order-deferred-flip-guaranteed-gap-stops-01  *(corpus, profile: strict)*

- TV closed trades: **792**
- **PineForge** 🟢 **excellent**  (emitted 792; in window engine 792 / TV 792; matched 792; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 792 / TV 792; matched 792; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟠 **weak**  (emitted 1124; in window engine 792 / TV 792; matched 792; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `92.3077%`
    - gates: pnl p90 92.3077%; other sizes 735

### 049-order-dual-four-bar-stop-no-close-01  *(corpus, profile: strict)*

- TV closed trades: **366**
- **PineForge** 🟢 **excellent**  (emitted 366; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 562; in window engine 366 / TV 366; matched 366; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 050-order-dual-stop-open-low-first-path-01  *(corpus, profile: strict)*

- TV closed trades: **189**
- **PineForge** 🟢 **excellent**  (emitted 189; in window engine 189 / TV 189; matched 189; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 296; in window engine 189 / TV 189; matched 189; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 051-order-dual-stop-source-order-short-first-01  *(corpus, profile: strict)*

- TV closed trades: **365**
- **PineForge** 🟢 **excellent**  (emitted 365; in window engine 365 / TV 365; matched 365; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 561; in window engine 365 / TV 365; matched 365; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 052-order-entry-implicit-reversal-exit-01  *(corpus, profile: strict)*

- TV closed trades: **1098**
- **PineForge** 🟢 **excellent**  (emitted 1098; in window engine 1098 / TV 1098; matched 1098; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1686; in window engine 1098 / TV 1098; matched 1098; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 053-order-flip-stop-no-paired-close-01  *(corpus, profile: strict)*

- TV closed trades: **724**
- **PineForge** 🟢 **excellent**  (emitted 723; in window engine 723 / TV 723; matched 723; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1032; in window engine 723 / TV 723; matched 723; coverage 99.9%)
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

- TV closed trades: **349**
- **PineForge** 🟢 **excellent**  (emitted 349; in window engine 349 / TV 349; matched 349; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 539; in window engine 349 / TV 349; matched 349; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 056-order-process-on-close-true-01  *(corpus, profile: strict)*

- TV closed trades: **857**
- **PineForge** 🟢 **excellent**  (emitted 857; in window engine 857 / TV 857; matched 857; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1194; in window engine 857 / TV 857; matched 857; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 057-order-same-id-market-entry-repeat-01  *(corpus, profile: strict)*

- TV closed trades: **732**
- **PineForge** 🟢 **excellent**  (emitted 732; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1124; in window engine 732 / TV 732; matched 732; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 058-order-same-id-stop-after-flat-01  *(corpus, profile: strict)*

- TV closed trades: **703**
- **PineForge** 🟢 **excellent**  (emitted 703; in window engine 703 / TV 703; matched 703; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1080; in window engine 703 / TV 703; matched 703; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 059-order-stop-entry-cancel-opposite-01  *(corpus, profile: strict)*

- TV closed trades: **1739**
- **PineForge** 🟢 **strong**  (emitted 1740; in window engine 1737 / TV 1737; matched 1737; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 11
- **PyneCore** 🟢 **strong**  (emitted 2407; in window engine 1737 / TV 1737; matched 1737; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 11
- **vectorbt** 🟠 **weak**  (emitted 2410; in window engine 1737 / TV 1737; matched 1737; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0817%`
    - PnL   p90:   `90.0000%`
    - gates: exit p90 0.0817%; pnl p90 90.0000%; other sizes 1390

### 060-order-stop-entry-touch-boundary-01  *(corpus, profile: strict)*

- TV closed trades: **548**
- **PineForge** 🟢 **excellent**  (emitted 548; in window engine 548 / TV 548; matched 548; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 840; in window engine 548 / TV 548; matched 548; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 061-pyramid-deferred-flip-close-all-01  *(corpus, profile: strict)*

- TV closed trades: **2356**
- **PineForge** 🟢 **excellent**  (emitted 2356; in window engine 2356 / TV 2356; matched 2356; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **strong**  (emitted 3282; in window engine 2355 / TV 2356; matched 2355; coverage 100.0%)
    - count delta: `0.0424%` (abs 1)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.04%
- **vectorbt** ⚪ n/a — no vectorbt_trades.csv

### 062-pyramid-flip-stop-pyramiding-2-01  *(corpus, profile: strict)*

- TV closed trades: **843**
- **PineForge** 🟢 **excellent**  (emitted 840; in window engine 840 / TV 840; matched 840; coverage 99.6%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1195; in window engine 840 / TV 840; matched 840; coverage 99.6%)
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

- TV closed trades: **396**
- **PineForge** 🟢 **excellent**  (emitted 396; in window engine 396 / TV 396; matched 396; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 562; in window engine 396 / TV 396; matched 396; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** 🟢 **excellent**  (emitted 562; in window engine 396 / TV 396; matched 396; coverage 100.0%)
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

- TV closed trades: **496**
- **PineForge** 🟢 **excellent**  (emitted 496; in window engine 496 / TV 496; matched 496; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 765; in window engine 496 / TV 496; matched 496; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 069-ta-closedtrades-risk-introspection-01  *(corpus, profile: strict)*

- TV closed trades: **751**
- **PineForge** 🟢 **strong**  (emitted 751; in window engine 751 / TV 751; matched 751; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 2
- **PyneCore** 🟢 **strong**  (emitted 1143; in window engine 751 / TV 751; matched 751; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: other sizes 2
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 070-ta-cog-10-signal-cross-01  *(corpus, profile: strict)*

- TV closed trades: **5803**
- **PineForge** 🟢 **excellent**  (emitted 5803; in window engine 5803 / TV 5803; matched 5803; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 8287; in window engine 5803 / TV 5803; matched 5803; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 071-ta-dual-thrust-open-anchored-range-01  *(corpus, profile: strict)*

- TV closed trades: **2871**
- **PineForge** 🟢 **excellent**  (emitted 2872; in window engine 2871 / TV 2871; matched 2871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4329; in window engine 2871 / TV 2871; matched 2871; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 072-ta-highestbars-lowestbars-breakout-01  *(corpus, profile: strict)*

- TV closed trades: **1587**
- **PineForge** 🟢 **strong**  (emitted 1592; in window engine 1591 / TV 1586; matched 1583; coverage 99.7%)
    - count delta: `0.6914%` (abs 11)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
    - gates: count Δ 0.69%
- **PyneCore** 🟢 **excellent**  (emitted 2448; in window engine 1586 / TV 1586; matched 1586; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 073-ta-inside-bar-engulfing-01  *(corpus, profile: strict)*

- TV closed trades: **3614**
- **PineForge** 🟢 **excellent**  (emitted 3613; in window engine 3613 / TV 3613; matched 3613; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4896; in window engine 3613 / TV 3613; matched 3613; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 074-ta-macd-histogram-reversal-01  *(corpus, profile: strict)*

- TV closed trades: **2816**
- **PineForge** 🟢 **excellent**  (emitted 2816; in window engine 2815 / TV 2815; matched 2815; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4318; in window engine 2815 / TV 2815; matched 2815; coverage 100.0%)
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

- TV closed trades: **5296**
- **PineForge** 🟢 **excellent**  (emitted 5296; in window engine 5296 / TV 5296; matched 5296; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 7439; in window engine 5296 / TV 5296; matched 5296; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 077-ta-pivot-array-unshift-pop-01  *(corpus, profile: strict)*

- TV closed trades: **829**
- **PineForge** 🟢 **excellent**  (emitted 829; in window engine 829 / TV 829; matched 829; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1247; in window engine 829 / TV 829; matched 829; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 078-ta-pivot-atr-stop-target-01  *(corpus, profile: strict)*

- TV closed trades: **1620**
- **PineForge** 🟢 **excellent**  (emitted 1620; in window engine 1620 / TV 1620; matched 1620; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2474; in window engine 1620 / TV 1620; matched 1620; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 079-ta-pivot-confirmed-break-01  *(corpus, profile: strict)*

- TV closed trades: **1115**
- **PineForge** 🟢 **excellent**  (emitted 1115; in window engine 1115 / TV 1115; matched 1115; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1544; in window engine 1115 / TV 1115; matched 1115; coverage 100.0%)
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

- TV closed trades: **350**
- **PineForge** 🟢 **excellent**  (emitted 350; in window engine 350 / TV 350; matched 350; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 532; in window engine 350 / TV 350; matched 350; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 082-ta-rsi14-cross-50-01  *(corpus, profile: strict)*

- TV closed trades: **4690**
- **PineForge** 🟢 **excellent**  (emitted 4690; in window engine 4690 / TV 4690; matched 4690; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 6507; in window engine 4690 / TV 4690; matched 4690; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 083-ta-rsi14-gt60-lt45-no-matrix-01  *(corpus, profile: strict)*

- TV closed trades: **785**
- **PineForge** 🟢 **excellent**  (emitted 785; in window engine 785 / TV 785; matched 785; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1086; in window engine 785 / TV 785; matched 785; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 084-ta-sar-flip-entry-01  *(corpus, profile: strict)*

- TV closed trades: **3082**
- **PineForge** 🟢 **excellent**  (emitted 3082; in window engine 3082 / TV 3082; matched 3082; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 4425; in window engine 3082 / TV 3082; matched 3082; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 085-ta-stdev-sma-expansion-break-01  *(corpus, profile: strict)*

- TV closed trades: **878**
- **PineForge** 🟢 **excellent**  (emitted 877; in window engine 877 / TV 877; matched 877; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1241; in window engine 877 / TV 877; matched 877; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 086-ta-str-match-regex-filter-01  *(corpus, profile: strict)*

- TV closed trades: **1917**
- **PineForge** 🟢 **excellent**  (emitted 1918; in window engine 1916 / TV 1916; matched 1916; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟠 **weak**  (emitted 2160; in window engine 1514 / TV 1917; matched 949; coverage 49.5%)
    - count delta: `79.9687%` (abs 1533)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.5114%`
    - PnL   p90:   `242.3246%`
    - gates: count Δ 79.97%; exit p90 0.5114%; pnl p90 242.3246%; coverage 49.5%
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

- TV closed trades: **2576**
- **PineForge** 🟢 **excellent**  (emitted 2576; in window engine 2576 / TV 2576; matched 2576; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3972; in window engine 2576 / TV 2576; matched 2576; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 089-ta-wpr-14-bands-01  *(corpus, profile: strict)*

- TV closed trades: **1847**
- **PineForge** 🟢 **excellent**  (emitted 1847; in window engine 1847 / TV 1847; matched 1847; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2624; in window engine 1847 / TV 1847; matched 1847; coverage 100.0%)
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

- TV closed trades: **1635**
- **PineForge** 🟢 **excellent**  (emitted 1635; in window engine 1635 / TV 1635; matched 1635; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 2271; in window engine 1635 / TV 1635; matched 1635; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 092-udt-method-extra-primitive-args-01  *(corpus, profile: strict)*

- TV closed trades: **2504**
- **PineForge** 🟢 **excellent**  (emitted 2504; in window engine 2504 / TV 2504; matched 2504; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 3504; in window engine 2504 / TV 2504; matched 2504; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 093-udt-method-in-switch-arms-01  *(corpus, profile: strict)*

- TV closed trades: **402**
- **PineForge** 🟢 **excellent**  (emitted 402; in window engine 402 / TV 402; matched 402; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 583; in window engine 402 / TV 402; matched 402; coverage 100.0%)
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

- TV closed trades: **705**
- **PineForge** 🟢 **excellent**  (emitted 705; in window engine 705 / TV 705; matched 705; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 982; in window engine 705 / TV 705; matched 705; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 096-udt-method-tuple-return-destructure-01  *(corpus, profile: strict)*

- TV closed trades: **1095**
- **PineForge** 🟢 **excellent**  (emitted 1095; in window engine 1094 / TV 1094; matched 1094; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1541; in window engine 1094 / TV 1094; matched 1094; coverage 99.9%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 097-udt-method-udt-return-from-func-01  *(corpus, profile: strict)*

- TV closed trades: **132**
- **PineForge** 🟢 **excellent**  (emitted 132; in window engine 132 / TV 132; matched 132; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 192; in window engine 132 / TV 132; matched 132; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **vectorbt** ⚪ n/a — no strategy_vbt.py port

### 098-udt-method-var-instance-streak-01  *(corpus, profile: strict)*

- TV closed trades: **1007**
- **PineForge** 🟢 **excellent**  (emitted 1007; in window engine 1007 / TV 1007; matched 1007; coverage 100.0%)
    - count delta: `0.0000%` (abs 0)
    - entry p90:   `0.0000%`
    - exit  p90:   `0.0000%`
    - PnL   p90:   `0.0000%`
- **PyneCore** 🟢 **excellent**  (emitted 1469; in window engine 1007 / TV 1007; matched 1007; coverage 100.0%)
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
