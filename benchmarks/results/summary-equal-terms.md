# Summary

**Equal terms:** both engines read the same prices from the bar with which TradingView's own run began (31 March 2025, 00:00 UTC; 5 April for eleven strategies) and know the market's smallest quantity, 0.0001. Account and averages are empty at that bar. PineForge 2.0.0 is the released image, PyneCore 6.18.1 the package from PyPI, both run on 2026-12-25. This price file has 38,365 bars, 37,885 for the eleven.

**Staged:** graded here: PineForge, PyneCore; vectorbt: ⏳ *not told, see summary.md*.

Match degree per the canonical corpus rubric (`scripts/verify_corpus.py::analyze_strategy`). Cells: tier (engine trades / TV trades inside the gated common window). ⚪ n/a = the engine produced no trade list for that strategy (reason in the cell).

| Strategy | Group | Profile | TV trades | PineForge | PyneCore | vectorbt |
|---|---|---|---:|---|---|---|
| 001-analyzer-anvil-percent-costs-01 | corpus | strict | 325 | 🟢 excellent (325 / 325) | 🟢 excellent (325 / 325) | ⏳ not told, see summary.md |
| 002-analyzer-parity-percent-of-equity-sizing-01 | corpus | strict | 57 | 🟢 excellent (57 / 57) | 🟢 excellent (57 / 57) | ⏳ not told, see summary.md |
| 003-array-atlas-momentum-rotation-01 | corpus | strict | 930 | 🟢 excellent (930 / 930) | 🟢 excellent (930 / 930) | ⏳ not told, see summary.md |
| 004-barstate-isconfirmed-magnifier-off-01b | corpus | strict | 871 | 🟢 excellent (871 / 871) | 🟢 excellent (871 / 871) | ⏳ not told, see summary.md |
| 005-bracket-compass-partial-ladder-01 | corpus | strict | 836 | 🟢 excellent (418 / 418) | 🟢 excellent (418 / 418) | ⏳ not told, see summary.md |
| 006-bracket-exit-tp-sl-fixed-01 | corpus | strict | 366 | 🟢 excellent (366 / 366) | 🟢 excellent (366 / 366) | ⏳ not told, see summary.md |
| 007-bracket-tp-sl-oca-reduce-isolate-01 | corpus | strict | 2240 | 🟢 excellent (2240 / 2240) | 🟢 excellent (2240 / 2240) | ⏳ not told, see summary.md |
| 008-bracket-trail-points-no-offset-explicit-01 | corpus | production | 782 | 🟢 excellent (782 / 782) | 🟢 excellent (782 / 782) | ⏳ not told, see summary.md |
| 009-bracket-trail-points-with-offset-only-01 | corpus | production | 710 | 🟢 excellent (710 / 710) | 🟢 excellent (710 / 710) | ⏳ not told, see summary.md |
| 010-cap-gatekeeper-intraday-risk-01 | corpus | strict | 302 | 🟢 excellent (302 / 302) | 🟢 excellent (302 / 302) | ⏳ not told, see summary.md |
| 011-composite-4emarsi-rsi-pullback-latch-01 | corpus | strict | 816 | 🟢 excellent (816 / 816) | 🟢 excellent (816 / 816) | ⏳ not told, see summary.md |
| 012-composite-boscurv-integration-01 | corpus | strict | 1026 | 🟢 excellent (1026 / 1026) | 🟢 excellent (1026 / 1026) | ⏳ not told, see summary.md |
| 013-composite-boscurv-pivot-bos-trigger-01 | corpus | strict | 906 | 🟢 excellent (906 / 906) | 🟢 excellent (906 / 906) | ⏳ not told, see summary.md |
| 014-composite-ies-adx-regime-classify-01 | corpus | strict | 682 | 🟢 excellent (682 / 682) | 🟢 excellent (682 / 682) | ⏳ not told, see summary.md |
| 015-composite-ies-cooldown-daily-cap-01 | corpus | strict | 727 | 🟢 excellent (727 / 727) | 🟢 excellent (727 / 727) | ⏳ not told, see summary.md |
| 016-composite-kanuck-calc-on-every-tick-01 | corpus | strict | 361 | 🟢 excellent (361 / 361) | 🟢 excellent (361 / 361) | ⏳ not told, see summary.md |
| 017-composite-kkb-ema-atr-breakout-band-01 | corpus | strict | 641 | 🟢 excellent (641 / 641) | 🟢 excellent (641 / 641) | ⏳ not told, see summary.md |
| 018-composite-kkb-kalman-filter-1d-01 | corpus | strict | 5487 | 🟢 excellent (5487 / 5487) | 🟢 excellent (5487 / 5487) | ⏳ not told, see summary.md |
| 019-composite-kkb-margin-100-pct-01 | corpus | strict | 2522 | 🟢 excellent (2522 / 2522) | 🟢 excellent (2522 / 2522) | ⏳ not told, see summary.md |
| 020-composite-marketshift-pivot-state-machine-01 | corpus | strict | 906 | 🟢 excellent (906 / 906) | 🟢 excellent (906 / 906) | ⏳ not told, see summary.md |
| 021-composite-scalping-integration-01 | corpus | strict | 3097 | 🟢 excellent (3097 / 3097) | 🟢 excellent (3097 / 3097) | ⏳ not told, see summary.md |
| 022-composite-trendmaster-line-new-projection-01 | corpus | strict | 1592 | 🟢 excellent (1592 / 1592) | 🟢 excellent (1592 / 1592) | ⏳ not told, see summary.md |
| 023-composite-trendmaster-three-tier-ema-state-01 | corpus | strict | 224 | 🟢 excellent (224 / 224) | 🟢 excellent (224 / 224) | ⏳ not told, see summary.md |
| 024-composite-trendmaster-trend-momentum-structure-gate-01 | corpus | strict | 362 | 🟢 excellent (362 / 362) | 🟢 excellent (362 / 362) | ⏳ not told, see summary.md |
| 025-composite-vcp-rsi-smooth-divergence-01 | corpus | strict | 142 | 🟢 excellent (142 / 142) | 🟢 excellent (142 / 142) | ⏳ not told, see summary.md |
| 026-composite-vcp-vol-zscore-anomaly-01 | corpus | strict | 591 | 🟢 excellent (591 / 591) | 🟢 excellent (591 / 591) | ⏳ not told, see summary.md |
| 027-composite-wunderscalper-integration-01 | corpus | strict | 3097 | 🟢 excellent (3097 / 3097) | 🟢 excellent (3097 / 3097) | ⏳ not told, see summary.md |
| 028-drawing-line-level-breakout | corpus | strict | 2265 | 🟢 excellent (2265 / 2265) | 🟢 excellent (2265 / 2265) | ⏳ not told, see summary.md |
| 029-drawing-visual-noise-geometry | corpus | strict | 2969 | 🟢 excellent (2969 / 2969) | 🟢 excellent (2969 / 2969) | ⏳ not told, see summary.md |
| 030-input-source-subscript-hl2-01 | corpus | strict | 16347 | 🟢 excellent (16347 / 16347) | 🟢 excellent (16347 / 16347) | ⏳ not told, see summary.md |
| 031-magnifier-tick-dist-volume-weighted-on-01 | corpus | strict | 871 | 🟢 excellent (871 / 871) | 🟢 excellent (871 / 871) | ⏳ not told, see summary.md |
| 032-map-mosaic-regime-weight-01 | corpus | strict | 836 | 🟢 excellent (836 / 836) | 🟢 excellent (836 / 836) | ⏳ not told, see summary.md |
| 033-math-kiln-power-efficiency-01 | corpus | strict | 28 | 🟢 excellent (28 / 28) | 🟢 excellent (28 / 28) | ⏳ not told, see summary.md |
| 034-matrix-bool-mask-transpose-roundtrip-01 | corpus | strict | 774 | 🟢 excellent (774 / 774) | 🟢 excellent (774 / 774) | ⏳ not told, see summary.md |
| 035-matrix-cadence-transpose-pairs-01 | corpus | strict | 2358 | 🟢 excellent (2358 / 2358) | 🟢 excellent (2358 / 2358) | ⏳ not told, see summary.md |
| 036-matrix-eigen-covariance-01 | corpus | strict | 542 | 🟢 excellent (542 / 542) | 🟢 excellent (542 / 542) | ⏳ not told, see summary.md |
| 037-mtf-daily-array-median-percentrank-01 | corpus | strict | 362 | 🟢 excellent (362 / 362) | 🟢 excellent (362 / 362) | ⏳ not told, see summary.md |
| 038-mtf-dual-tf-60-240-rising-01 | corpus | strict | 736 | 🟢 excellent (736 / 736) | 🟢 excellent (736 / 736) | ⏳ not told, see summary.md |
| 039-mtf-htf-60-close-change-baseline-01 | corpus | strict | 8779 | 🟢 excellent (8779 / 8779) | 🟢 excellent (8779 / 8779) | ⏳ not told, see summary.md |
| 040-mtf-htf-weekly-sma-cross-01 | corpus | strict | 102 | 🟢 excellent (102 / 102) | 🟢 excellent (102 / 102) | ⏳ not told, see summary.md |
| 041-mtf-orbit-trend-01 | corpus | strict | 289 | 🟢 excellent (289 / 289) | 🟢 excellent (289 / 289) | ⏳ not told, see summary.md |
| 042-mtf-triple-tf-macd-hist-confluence-01 | corpus | strict | 24 | 🟢 excellent (24 / 24) | 🟢 excellent (24 / 24) | ⏳ not told, see summary.md |
| 043-na-deep-history-int-na-01 | corpus | strict | 106 | 🟢 strong (105 / 106) | 🟢 strong (105 / 106) | ⏳ not told, see summary.md |
| 044-oca-multi-bracket-isolation-01 | corpus | strict | 1244 | 🟢 excellent (622 / 622) | 🟢 excellent (622 / 622) | ⏳ not told, see summary.md |
| 045-oca-raw-strategy-order-reduce-01 | corpus | strict | 366 | 🟢 excellent (366 / 366) | 🟢 excellent (366 / 366) | ⏳ not told, see summary.md |
| 046-order-close-immediate-vs-next-bar-01 | corpus | strict | 732 | 🟢 excellent (732 / 732) | 🟢 excellent (732 / 732) | ⏳ not told, see summary.md |
| 047-order-cross-exit-close-same-pass-01 | corpus | strict | 732 | 🟢 excellent (732 / 732) | 🟢 excellent (732 / 732) | ⏳ not told, see summary.md |
| 048-order-deferred-flip-guaranteed-gap-stops-01 | corpus | strict | 792 | 🟢 excellent (792 / 792) | 🟢 excellent (792 / 792) | ⏳ not told, see summary.md |
| 049-order-dual-four-bar-stop-no-close-01 | corpus | strict | 366 | 🟢 excellent (366 / 366) | 🟢 excellent (366 / 366) | ⏳ not told, see summary.md |
| 050-order-dual-stop-open-low-first-path-01 | corpus | strict | 189 | 🟢 excellent (189 / 189) | 🟢 excellent (189 / 189) | ⏳ not told, see summary.md |
| 051-order-dual-stop-source-order-short-first-01 | corpus | strict | 365 | 🟢 excellent (365 / 365) | 🟢 excellent (365 / 365) | ⏳ not told, see summary.md |
| 052-order-entry-implicit-reversal-exit-01 | corpus | strict | 1098 | 🟢 excellent (1098 / 1098) | 🟢 excellent (1098 / 1098) | ⏳ not told, see summary.md |
| 053-order-flip-stop-no-paired-close-01 | corpus | strict | 724 | 🟢 excellent (724 / 724) | 🟢 excellent (724 / 724) | ⏳ not told, see summary.md |
| 054-order-keystone-limit-replace-01 | corpus | strict | 686 | 🟢 excellent (686 / 686) | 🟢 excellent (686 / 686) | ⏳ not told, see summary.md |
| 055-order-one-side-four-bar-far-opposite-01 | corpus | strict | 349 | 🟢 excellent (349 / 349) | 🟢 excellent (349 / 349) | ⏳ not told, see summary.md |
| 056-order-process-on-close-true-01 | corpus | strict | 857 | 🟢 excellent (857 / 857) | 🟢 excellent (857 / 857) | ⏳ not told, see summary.md |
| 057-order-same-id-market-entry-repeat-01 | corpus | strict | 732 | 🟢 excellent (732 / 732) | 🟢 excellent (732 / 732) | ⏳ not told, see summary.md |
| 058-order-same-id-stop-after-flat-01 | corpus | strict | 703 | 🟢 excellent (703 / 703) | 🟢 excellent (703 / 703) | ⏳ not told, see summary.md |
| 059-order-stop-entry-cancel-opposite-01 | corpus | strict | 1739 | 🟢 excellent (1739 / 1739) | 🟢 excellent (1739 / 1739) | ⏳ not told, see summary.md |
| 060-order-stop-entry-touch-boundary-01 | corpus | strict | 548 | 🟢 excellent (548 / 548) | 🟢 excellent (548 / 548) | ⏳ not told, see summary.md |
| 061-pyramid-deferred-flip-close-all-01 | corpus | strict | 2356 | 🟢 excellent (2356 / 2356) | 🟢 strong (2355 / 2356) | ⏳ not told, see summary.md |
| 062-pyramid-flip-stop-pyramiding-2-01 | corpus | strict | 843 | 🟢 excellent (843 / 843) | 🟢 excellent (843 / 843) | ⏳ not told, see summary.md |
| 063-session-borough-new-york-01 | corpus | strict | 159 | 🟢 excellent (159 / 159) | 🟢 excellent (159 / 159) | ⏳ not told, see summary.md |
| 064-session-ny-spring-forward-dst-01 | corpus | strict | 396 | 🟢 excellent (396 / 396) | 🟢 excellent (396 / 396) | ⏳ not told, see summary.md |
| 065-stats-ledger-outcome-throttle-01 | corpus | strict | 425 | 🟢 excellent (425 / 425) | 🟢 excellent (425 / 425) | ⏳ not told, see summary.md |
| 066-syntax-glyph-string-regex-01 | corpus | strict | 271 | 🟢 excellent (271 / 271) | 🟢 excellent (271 / 271) | ⏳ not told, see summary.md |
| 067-ta-aperture-cog-linreg-01 | corpus | strict | 530 | 🟢 excellent (530 / 530) | 🟢 excellent (530 / 530) | ⏳ not told, see summary.md |
| 068-ta-bb-rsi-mean-reversion-01 | corpus | strict | 496 | 🟢 excellent (496 / 496) | 🟢 excellent (496 / 496) | ⏳ not told, see summary.md |
| 069-ta-closedtrades-risk-introspection-01 | corpus | strict | 751 | 🟢 excellent (751 / 751) | 🟢 excellent (751 / 751) | ⏳ not told, see summary.md |
| 070-ta-cog-10-signal-cross-01 | corpus | strict | 5803 | 🟢 excellent (5803 / 5803) | 🟢 excellent (5803 / 5803) | ⏳ not told, see summary.md |
| 071-ta-dual-thrust-open-anchored-range-01 | corpus | strict | 2871 | 🟢 excellent (2871 / 2871) | 🟢 excellent (2871 / 2871) | ⏳ not told, see summary.md |
| 072-ta-highestbars-lowestbars-breakout-01 | corpus | strict | 1587 | 🟢 strong (1592 / 1587) | 🟢 strong (1592 / 1587) | ⏳ not told, see summary.md |
| 073-ta-inside-bar-engulfing-01 | corpus | strict | 3614 | 🟢 excellent (3614 / 3614) | 🟢 excellent (3614 / 3614) | ⏳ not told, see summary.md |
| 074-ta-macd-histogram-reversal-01 | corpus | strict | 2816 | 🟢 excellent (2816 / 2816) | 🟢 excellent (2816 / 2816) | ⏳ not told, see summary.md |
| 075-ta-mantle-keltner-regime-01 | corpus | strict | 379 | 🟢 excellent (379 / 379) | 🟢 excellent (379 / 379) | ⏳ not told, see summary.md |
| 076-ta-obv-ema-cross-01 | corpus | strict | 5296 | 🟢 excellent (5296 / 5296) | 🟢 excellent (5296 / 5296) | ⏳ not told, see summary.md |
| 077-ta-pivot-array-unshift-pop-01 | corpus | strict | 829 | 🟢 excellent (829 / 829) | 🟢 excellent (829 / 829) | ⏳ not told, see summary.md |
| 078-ta-pivot-atr-stop-target-01 | corpus | strict | 1620 | 🟢 excellent (1620 / 1620) | 🟢 excellent (1620 / 1620) | ⏳ not told, see summary.md |
| 079-ta-pivot-confirmed-break-01 | corpus | strict | 1115 | 🟢 excellent (1115 / 1115) | 🟢 excellent (1115 / 1115) | ⏳ not told, see summary.md |
| 080-ta-plumbline-pvt-vwma-01 | corpus | strict | 1371 | 🟢 excellent (1371 / 1371) | 🟢 excellent (1371 / 1371) | ⏳ not told, see summary.md |
| 081-ta-rsi-bb-self-bands-01 | corpus | strict | 350 | 🟢 excellent (350 / 350) | 🟢 excellent (350 / 350) | ⏳ not told, see summary.md |
| 082-ta-rsi14-cross-50-01 | corpus | strict | 4690 | 🟢 excellent (4690 / 4690) | 🟢 excellent (4690 / 4690) | ⏳ not told, see summary.md |
| 083-ta-rsi14-gt60-lt45-no-matrix-01 | corpus | strict | 785 | 🟢 excellent (785 / 785) | 🟢 excellent (785 / 785) | ⏳ not told, see summary.md |
| 084-ta-sar-flip-entry-01 | corpus | strict | 3082 | 🟢 excellent (3082 / 3082) | 🟢 excellent (3082 / 3082) | ⏳ not told, see summary.md |
| 085-ta-stdev-sma-expansion-break-01 | corpus | strict | 878 | 🟢 excellent (878 / 878) | 🟢 excellent (878 / 878) | ⏳ not told, see summary.md |
| 086-ta-str-match-regex-filter-01 | corpus | strict | 1917 | 🟢 excellent (1917 / 1917) | 🟠 weak (1512 / 1917) | ⏳ not told, see summary.md |
| 087-ta-torque-tsi-signal-01 | corpus | strict | 402 | 🟢 excellent (402 / 402) | 🟢 excellent (402 / 402) | ⏳ not told, see summary.md |
| 088-ta-vwma-vs-sma-divergence-01 | corpus | strict | 2576 | 🟢 excellent (2576 / 2576) | 🟢 excellent (2576 / 2576) | ⏳ not told, see summary.md |
| 089-ta-wpr-14-bands-01 | corpus | strict | 1847 | 🟢 excellent (1847 / 1847) | 🟢 excellent (1847 / 1847) | ⏳ not told, see summary.md |
| 090-ta-zenith-rci-wpr-01 | corpus | strict | 949 | 🟢 excellent (949 / 949) | 🟢 excellent (949 / 949) | ⏳ not told, see summary.md |
| 091-udt-method-drives-strategy-entry-01 | corpus | strict | 1635 | 🟢 excellent (1635 / 1635) | 🟢 excellent (1635 / 1635) | ⏳ not told, see summary.md |
| 092-udt-method-extra-primitive-args-01 | corpus | strict | 2504 | 🟢 excellent (2504 / 2504) | 🟢 excellent (2504 / 2504) | ⏳ not told, see summary.md |
| 093-udt-method-in-switch-arms-01 | corpus | strict | 402 | 🟢 excellent (402 / 402) | 🟢 excellent (402 / 402) | ⏳ not told, see summary.md |
| 094-udt-method-in-while-loop-01 | corpus | strict | 306 | 🟢 excellent (306 / 306) | 🟢 excellent (306 / 306) | ⏳ not told, see summary.md |
| 095-udt-method-reads-strategy-state-01 | corpus | strict | 705 | 🟢 excellent (705 / 705) | 🟢 excellent (705 / 705) | ⏳ not told, see summary.md |
| 096-udt-method-tuple-return-destructure-01 | corpus | strict | 1095 | 🟢 excellent (1095 / 1095) | 🟢 excellent (1095 / 1095) | ⏳ not told, see summary.md |
| 097-udt-method-udt-return-from-func-01 | corpus | strict | 132 | 🟢 excellent (132 / 132) | 🟢 excellent (132 / 132) | ⏳ not told, see summary.md |
| 098-udt-method-var-instance-streak-01 | corpus | strict | 1007 | 🟢 excellent (1007 / 1007) | 🟢 excellent (1007 / 1007) | ⏳ not told, see summary.md |
| 099-udt-tessellate-tuple-method-01 | corpus | strict | 426 | 🟢 excellent (426 / 426) | 🟢 excellent (426 / 426) | ⏳ not told, see summary.md |
| 100-vwap-bands-mean-reversion-2sigma-01 | corpus | strict | 241 | 🟢 excellent (241 / 241) | 🟢 excellent (241 / 241) | ⏳ not told, see summary.md |

## Tallies

| Scope | Engine | Strategies graded | Trades emitted | TV trades | excellent | strong | moderate | weak | minimal | anomaly | engine_only | n/a |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| corpus (100) | PineForge | 100 | 143,108 | 139,665 | 98 | 2 | 0 | 0 | 0 | 0 | 0 | 0 |
| corpus (100) | PyneCore | 100 | 142,700 | 139,665 | 96 | 3 | 0 | 1 | 0 | 0 | 0 | 0 |
| all (100) | PineForge | 100 | 143,108 | 139,665 | 98 | 2 | 0 | 0 | 0 | 0 | 0 | 0 |
| all (100) | PyneCore | 100 | 142,700 | 139,665 | 96 | 3 | 0 | 1 | 0 | 0 | 0 | 0 |

## PineForge: non-excellent rows

| Strategy | Group | Tier | Failing gates / reason | count Δ (abs) | entry p90 | exit p90 | PnL p90 | coverage |
|---|---|---|---|---:|---:|---:|---:|---:|
| 043-na-deep-history-int-na-01 | corpus | strong | count Δ 0.94% | 0.9434% (1) | 0.0000% | 0.0000% | 0.0000% | 99.1% |
| 072-ta-highestbars-lowestbars-breakout-01 | corpus | strong | count Δ 0.69% | 0.6910% (11) | 0.0000% | 0.0000% | 0.0000% | 99.8% |

PineForge non-excellent rows by failing-gate set: count 2.

## PyneCore: non-excellent rows

| Strategy | Group | Tier | Failing gates / reason | count Δ (abs) | entry p90 | exit p90 | PnL p90 | coverage |
|---|---|---|---|---:|---:|---:|---:|---:|
| 043-na-deep-history-int-na-01 | corpus | strong | count Δ 0.94% | 0.9434% (1) | 0.0000% | 0.0000% | 0.0000% | 99.1% |
| 061-pyramid-deferred-flip-close-all-01 | corpus | strong | count Δ 0.04% | 0.0424% (1) | 0.0000% | 0.0000% | 0.0000% | 100.0% |
| 072-ta-highestbars-lowestbars-breakout-01 | corpus | strong | count Δ 0.69% | 0.6910% (11) | 0.0000% | 0.0000% | 0.0000% | 99.8% |
| 086-ta-str-match-regex-filter-01 | corpus | weak | count Δ 79.97%; exit p90 0.5082%; pnl p90 241.3952%; coverage 49.5% | 79.9687% (1533) | 0.0000% | 0.5082% | 241.3952% | 49.5% |

PyneCore non-excellent rows by failing-gate set: count 3, count+exit+pnl+coverage 1.
