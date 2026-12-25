# Summary

**Equal terms:** both engines read the same prices from the bar with which TradingView's own run began (31 March 2025, 00:00 UTC; 5 April for eleven strategies, 1 January 2020 for 042) and know the market's smallest quantity, 0.0001. Account and averages are empty at that bar. PineForge 2.0.0 is the released image, PyneCore 6.18.1 the package from PyPI, both run on 2026-12-25 by `equal_terms.py`.

**Staged:** graded here: PineForge, PyneCore; vectorbt: ⏳ *not told, see summary.md*.

Match degree per the canonical corpus rubric (`scripts/verify_corpus.py::analyze_strategy`). Cells: tier (engine trades / TV trades inside the gated common window). ⚪ n/a = the engine produced no trade list for that strategy (reason in the cell).

| Strategy | Group | Profile | TV trades | PineForge | PyneCore | vectorbt |
|---|---|---|---:|---|---|---|
| 001-analyzer-anvil-percent-costs-01 | corpus | strict | 325 | 🟢 excellent (325 / 325) | 🟢 excellent (325 / 325) | ⏳ not told, see summary.md |
| 002-analyzer-parity-percent-of-equity-sizing-01 | corpus | strict | 57 | 🟢 excellent (57 / 57) | 🟢 excellent (57 / 57) | ⏳ not told, see summary.md |
| 003-array-atlas-momentum-rotation-01 | corpus | strict | 930 | 🟢 excellent (930 / 930) | 🟢 excellent (930 / 930) | ⏳ not told, see summary.md |
| 004-barstate-isconfirmed-magnifier-off-01b | corpus | strict | 876 | 🟢 excellent (876 / 876) | 🟢 excellent (876 / 876) | ⏳ not told, see summary.md |
| 005-bracket-compass-partial-ladder-01 | corpus | strict | 836 | 🟢 excellent (418 / 418) | 🟢 excellent (418 / 418) | ⏳ not told, see summary.md |
| 006-bracket-exit-tp-sl-fixed-01 | corpus | strict | 399 | 🟢 excellent (399 / 399) | 🟢 excellent (399 / 399) | ⏳ not told, see summary.md |
| 007-bracket-tp-sl-oca-reduce-isolate-01 | corpus | strict | 2256 | 🟢 excellent (2256 / 2256) | 🟢 excellent (2256 / 2256) | ⏳ not told, see summary.md |
| 008-bracket-trail-points-no-offset-explicit-01 | corpus | production | 788 | 🟢 excellent (788 / 788) | 🟢 excellent (788 / 788) | ⏳ not told, see summary.md |
| 009-bracket-trail-points-with-offset-only-01 | corpus | production | 774 | 🟢 excellent (774 / 774) | 🟢 excellent (774 / 774) | ⏳ not told, see summary.md |
| 010-cap-gatekeeper-intraday-risk-01 | corpus | strict | 302 | 🟢 excellent (302 / 302) | 🟢 excellent (302 / 302) | ⏳ not told, see summary.md |
| 011-composite-4emarsi-rsi-pullback-latch-01 | corpus | strict | 822 | 🟢 excellent (822 / 822) | 🟢 excellent (822 / 822) | ⏳ not told, see summary.md |
| 012-composite-boscurv-integration-01 | corpus | strict | 1032 | 🟢 excellent (1032 / 1032) | 🟢 excellent (1032 / 1032) | ⏳ not told, see summary.md |
| 013-composite-boscurv-pivot-bos-trigger-01 | corpus | strict | 912 | 🟢 excellent (912 / 912) | 🟢 excellent (912 / 912) | ⏳ not told, see summary.md |
| 014-composite-ies-adx-regime-classify-01 | corpus | strict | 687 | 🟢 excellent (687 / 687) | 🟢 excellent (687 / 687) | ⏳ not told, see summary.md |
| 015-composite-ies-cooldown-daily-cap-01 | corpus | strict | 732 | 🟢 excellent (732 / 732) | 🟢 excellent (732 / 732) | ⏳ not told, see summary.md |
| 016-composite-kanuck-calc-on-every-tick-01 | corpus | strict | 362 | 🟢 excellent (362 / 362) | 🟢 excellent (362 / 362) | ⏳ not told, see summary.md |
| 017-composite-kkb-ema-atr-breakout-band-01 | corpus | strict | 647 | 🟢 excellent (647 / 647) | 🟢 excellent (647 / 647) | ⏳ not told, see summary.md |
| 018-composite-kkb-kalman-filter-1d-01 | corpus | strict | 5525 | 🟢 excellent (5525 / 5525) | 🟢 excellent (5525 / 5525) | ⏳ not told, see summary.md |
| 019-composite-kkb-margin-100-pct-01 | corpus | strict | 2542 | 🟢 excellent (2542 / 2542) | 🟢 excellent (2542 / 2542) | ⏳ not told, see summary.md |
| 020-composite-marketshift-pivot-state-machine-01 | corpus | strict | 912 | 🟢 excellent (912 / 912) | 🟢 excellent (912 / 912) | ⏳ not told, see summary.md |
| 021-composite-scalping-integration-01 | corpus | strict | 3121 | 🟢 excellent (3121 / 3121) | 🟢 excellent (3121 / 3121) | ⏳ not told, see summary.md |
| 022-composite-trendmaster-line-new-projection-01 | corpus | strict | 1602 | 🟢 excellent (1602 / 1602) | 🟢 excellent (1602 / 1602) | ⏳ not told, see summary.md |
| 023-composite-trendmaster-three-tier-ema-state-01 | corpus | strict | 225 | 🟢 excellent (225 / 225) | 🟢 excellent (225 / 225) | ⏳ not told, see summary.md |
| 024-composite-trendmaster-trend-momentum-structure-gate-01 | corpus | strict | 363 | 🟢 excellent (363 / 363) | 🟢 excellent (363 / 363) | ⏳ not told, see summary.md |
| 025-composite-vcp-rsi-smooth-divergence-01 | corpus | strict | 143 | 🟢 excellent (143 / 143) | 🟢 excellent (143 / 143) | ⏳ not told, see summary.md |
| 026-composite-vcp-vol-zscore-anomaly-01 | corpus | strict | 594 | 🟢 excellent (594 / 594) | 🟢 excellent (594 / 594) | ⏳ not told, see summary.md |
| 027-composite-wunderscalper-integration-01 | corpus | strict | 3121 | 🟢 excellent (3121 / 3121) | 🟢 excellent (3121 / 3121) | ⏳ not told, see summary.md |
| 028-drawing-line-level-breakout | corpus | strict | 2285 | 🟢 excellent (2285 / 2285) | 🟢 excellent (2285 / 2285) | ⏳ not told, see summary.md |
| 029-drawing-visual-noise-geometry | corpus | strict | 2991 | 🟢 excellent (2991 / 2991) | 🟢 excellent (2991 / 2991) | ⏳ not told, see summary.md |
| 030-input-source-subscript-hl2-01 | corpus | strict | 16472 | 🟢 excellent (16472 / 16472) | 🟢 excellent (16472 / 16472) | ⏳ not told, see summary.md |
| 031-magnifier-tick-dist-volume-weighted-on-01 | corpus | strict | 876 | 🟢 excellent (876 / 876) | 🟢 excellent (876 / 876) | ⏳ not told, see summary.md |
| 032-map-mosaic-regime-weight-01 | corpus | strict | 836 | 🟢 excellent (836 / 836) | 🟢 excellent (836 / 836) | ⏳ not told, see summary.md |
| 033-math-kiln-power-efficiency-01 | corpus | strict | 28 | 🟢 excellent (28 / 28) | 🟢 excellent (28 / 28) | ⏳ not told, see summary.md |
| 034-matrix-bool-mask-transpose-roundtrip-01 | corpus | strict | 779 | 🟢 excellent (779 / 779) | 🟢 excellent (779 / 779) | ⏳ not told, see summary.md |
| 035-matrix-cadence-transpose-pairs-01 | corpus | strict | 2358 | 🟢 excellent (2358 / 2358) | 🟢 excellent (2358 / 2358) | ⏳ not told, see summary.md |
| 036-matrix-eigen-covariance-01 | corpus | strict | 542 | 🟢 excellent (542 / 542) | 🟢 excellent (542 / 542) | ⏳ not told, see summary.md |
| 037-mtf-daily-array-median-percentrank-01 | corpus | strict | 386 | 🟢 excellent (386 / 386) | 🟢 excellent (386 / 386) | ⏳ not told, see summary.md |
| 038-mtf-dual-tf-60-240-rising-01 | corpus | strict | 804 | 🟢 excellent (804 / 804) | 🟢 excellent (804 / 804) | ⏳ not told, see summary.md |
| 039-mtf-htf-60-close-change-baseline-01 | corpus | strict | 9451 | 🟢 excellent (9451 / 9451) | 🟢 excellent (9451 / 9451) | ⏳ not told, see summary.md |
| 040-mtf-htf-weekly-sma-cross-01 | corpus | strict | 102 | 🟢 excellent (102 / 102) | 🟢 excellent (102 / 102) | ⏳ not told, see summary.md |
| 041-mtf-orbit-trend-01 | corpus | strict | 289 | 🟢 excellent (289 / 289) | 🟢 excellent (289 / 289) | ⏳ not told, see summary.md |
| 042-mtf-triple-tf-macd-hist-confluence-01 | corpus | strict | 152 | 🟢 excellent (152 / 152) | 🟢 excellent (152 / 152) | ⏳ not told, see summary.md |
| 043-na-deep-history-int-na-01 | corpus | strict | 105 | 🟢 excellent (105 / 105) | 🟢 excellent (105 / 105) | ⏳ not told, see summary.md |
| 044-oca-multi-bracket-isolation-01 | corpus | strict | 1250 | 🟢 excellent (625 / 625) | 🟢 excellent (625 / 625) | ⏳ not told, see summary.md |
| 045-oca-raw-strategy-order-reduce-01 | corpus | strict | 399 | 🟢 excellent (399 / 399) | 🟢 excellent (399 / 399) | ⏳ not told, see summary.md |
| 046-order-close-immediate-vs-next-bar-01 | corpus | strict | 798 | 🟢 excellent (798 / 798) | 🟢 excellent (798 / 798) | ⏳ not told, see summary.md |
| 047-order-cross-exit-close-same-pass-01 | corpus | strict | 798 | 🟢 excellent (798 / 798) | 🟢 excellent (798 / 798) | ⏳ not told, see summary.md |
| 048-order-deferred-flip-guaranteed-gap-stops-01 | corpus | strict | 798 | 🟢 excellent (798 / 798) | 🟢 excellent (798 / 798) | ⏳ not told, see summary.md |
| 049-order-dual-four-bar-stop-no-close-01 | corpus | strict | 399 | 🟢 excellent (399 / 399) | 🟢 excellent (399 / 399) | ⏳ not told, see summary.md |
| 050-order-dual-stop-open-low-first-path-01 | corpus | strict | 213 | 🟢 excellent (213 / 213) | 🟢 excellent (213 / 213) | ⏳ not told, see summary.md |
| 051-order-dual-stop-source-order-short-first-01 | corpus | strict | 399 | 🟢 excellent (399 / 399) | 🟢 excellent (399 / 399) | ⏳ not told, see summary.md |
| 052-order-entry-implicit-reversal-exit-01 | corpus | strict | 1197 | 🟢 excellent (1197 / 1197) | 🟢 excellent (1197 / 1197) | ⏳ not told, see summary.md |
| 053-order-flip-stop-no-paired-close-01 | corpus | strict | 729 | 🟢 excellent (729 / 729) | 🟢 excellent (729 / 729) | ⏳ not told, see summary.md |
| 054-order-keystone-limit-replace-01 | corpus | strict | 686 | 🟢 excellent (686 / 686) | 🟢 excellent (686 / 686) | ⏳ not told, see summary.md |
| 055-order-one-side-four-bar-far-opposite-01 | corpus | strict | 382 | 🟢 excellent (382 / 382) | 🟢 excellent (382 / 382) | ⏳ not told, see summary.md |
| 056-order-process-on-close-true-01 | corpus | strict | 862 | 🟢 excellent (862 / 862) | 🟢 excellent (862 / 862) | ⏳ not told, see summary.md |
| 057-order-same-id-market-entry-repeat-01 | corpus | strict | 798 | 🟢 excellent (798 / 798) | 🟢 excellent (798 / 798) | ⏳ not told, see summary.md |
| 058-order-same-id-stop-after-flat-01 | corpus | strict | 768 | 🟢 excellent (768 / 768) | 🟢 excellent (768 / 768) | ⏳ not told, see summary.md |
| 059-order-stop-entry-cancel-opposite-01 | corpus | strict | 1747 | 🟢 excellent (1747 / 1747) | 🟢 excellent (1747 / 1747) | ⏳ not told, see summary.md |
| 060-order-stop-entry-touch-boundary-01 | corpus | strict | 593 | 🟢 excellent (593 / 593) | 🟢 excellent (593 / 593) | ⏳ not told, see summary.md |
| 061-pyramid-deferred-flip-close-all-01 | corpus | strict | 2371 | 🟢 excellent (2371 / 2371) | 🟢 strong (2370 / 2371) | ⏳ not told, see summary.md |
| 062-pyramid-flip-stop-pyramiding-2-01 | corpus | strict | 849 | 🟢 excellent (849 / 849) | 🟢 excellent (849 / 849) | ⏳ not told, see summary.md |
| 063-session-borough-new-york-01 | corpus | strict | 159 | 🟢 excellent (159 / 159) | 🟢 excellent (159 / 159) | ⏳ not told, see summary.md |
| 064-session-ny-spring-forward-dst-01 | corpus | strict | 399 | 🟢 excellent (399 / 399) | 🟢 excellent (399 / 399) | ⏳ not told, see summary.md |
| 065-stats-ledger-outcome-throttle-01 | corpus | strict | 425 | 🟢 excellent (425 / 425) | 🟢 excellent (425 / 425) | ⏳ not told, see summary.md |
| 066-syntax-glyph-string-regex-01 | corpus | strict | 271 | 🟢 excellent (271 / 271) | 🟢 excellent (271 / 271) | ⏳ not told, see summary.md |
| 067-ta-aperture-cog-linreg-01 | corpus | strict | 530 | 🟢 excellent (530 / 530) | 🟢 excellent (530 / 530) | ⏳ not told, see summary.md |
| 068-ta-bb-rsi-mean-reversion-01 | corpus | strict | 532 | 🟢 excellent (532 / 532) | 🟢 excellent (532 / 532) | ⏳ not told, see summary.md |
| 069-ta-closedtrades-risk-introspection-01 | corpus | strict | 807 | 🟢 excellent (807 / 807) | 🟢 excellent (807 / 807) | ⏳ not told, see summary.md |
| 070-ta-cog-10-signal-cross-01 | corpus | strict | 5846 | 🟢 excellent (5846 / 5846) | 🟢 excellent (5846 / 5846) | ⏳ not told, see summary.md |
| 071-ta-dual-thrust-open-anchored-range-01 | corpus | strict | 3079 | 🟢 excellent (3079 / 3079) | 🟢 excellent (3079 / 3079) | ⏳ not told, see summary.md |
| 072-ta-highestbars-lowestbars-breakout-01 | corpus | strict | 1715 | 🟢 excellent (1715 / 1715) | 🟢 excellent (1715 / 1715) | ⏳ not told, see summary.md |
| 073-ta-inside-bar-engulfing-01 | corpus | strict | 3645 | 🟢 excellent (3645 / 3645) | 🟢 excellent (3645 / 3645) | ⏳ not told, see summary.md |
| 074-ta-macd-histogram-reversal-01 | corpus | strict | 3027 | 🟢 excellent (3027 / 3027) | 🟢 excellent (3027 / 3027) | ⏳ not told, see summary.md |
| 075-ta-mantle-keltner-regime-01 | corpus | strict | 379 | 🟢 excellent (379 / 379) | 🟢 excellent (379 / 379) | ⏳ not told, see summary.md |
| 076-ta-obv-ema-cross-01 | corpus | strict | 5330 | 🟢 excellent (5330 / 5330) | 🟢 excellent (5330 / 5330) | ⏳ not told, see summary.md |
| 077-ta-pivot-array-unshift-pop-01 | corpus | strict | 899 | 🟢 excellent (899 / 899) | 🟢 excellent (899 / 899) | ⏳ not told, see summary.md |
| 078-ta-pivot-atr-stop-target-01 | corpus | strict | 1753 | 🟢 excellent (1753 / 1753) | 🟢 excellent (1753 / 1753) | ⏳ not told, see summary.md |
| 079-ta-pivot-confirmed-break-01 | corpus | strict | 1124 | 🟢 excellent (1124 / 1124) | 🟢 excellent (1124 / 1124) | ⏳ not told, see summary.md |
| 080-ta-plumbline-pvt-vwma-01 | corpus | strict | 1371 | 🟢 excellent (1371 / 1371) | 🟢 excellent (1371 / 1371) | ⏳ not told, see summary.md |
| 081-ta-rsi-bb-self-bands-01 | corpus | strict | 385 | 🟢 excellent (385 / 385) | 🟢 excellent (385 / 385) | ⏳ not told, see summary.md |
| 082-ta-rsi14-cross-50-01 | corpus | strict | 4720 | 🟢 excellent (4720 / 4720) | 🟢 excellent (4720 / 4720) | ⏳ not told, see summary.md |
| 083-ta-rsi14-gt60-lt45-no-matrix-01 | corpus | strict | 790 | 🟢 excellent (790 / 790) | 🟢 excellent (790 / 790) | ⏳ not told, see summary.md |
| 084-ta-sar-flip-entry-01 | corpus | strict | 3104 | 🟢 excellent (3104 / 3104) | 🟢 excellent (3104 / 3104) | ⏳ not told, see summary.md |
| 085-ta-stdev-sma-expansion-break-01 | corpus | strict | 882 | 🟢 excellent (882 / 882) | 🟢 excellent (882 / 882) | ⏳ not told, see summary.md |
| 086-ta-str-match-regex-filter-01 | corpus | strict | 1934 | 🟢 excellent (1934 / 1934) | 🟠 weak (1527 / 1934) | ⏳ not told, see summary.md |
| 087-ta-torque-tsi-signal-01 | corpus | strict | 402 | 🟢 excellent (402 / 402) | 🟢 excellent (402 / 402) | ⏳ not told, see summary.md |
| 088-ta-vwma-vs-sma-divergence-01 | corpus | strict | 2790 | 🟢 excellent (2790 / 2790) | 🟢 excellent (2790 / 2790) | ⏳ not told, see summary.md |
| 089-ta-wpr-14-bands-01 | corpus | strict | 1860 | 🟢 excellent (1860 / 1860) | 🟢 excellent (1860 / 1860) | ⏳ not told, see summary.md |
| 090-ta-zenith-rci-wpr-01 | corpus | strict | 949 | 🟢 excellent (949 / 949) | 🟢 excellent (949 / 949) | ⏳ not told, see summary.md |
| 091-udt-method-drives-strategy-entry-01 | corpus | strict | 1645 | 🟢 excellent (1645 / 1645) | 🟢 excellent (1645 / 1645) | ⏳ not told, see summary.md |
| 092-udt-method-extra-primitive-args-01 | corpus | strict | 2522 | 🟢 excellent (2522 / 2522) | 🟢 excellent (2522 / 2522) | ⏳ not told, see summary.md |
| 093-udt-method-in-switch-arms-01 | corpus | strict | 404 | 🟢 excellent (404 / 404) | 🟢 excellent (404 / 404) | ⏳ not told, see summary.md |
| 094-udt-method-in-while-loop-01 | corpus | strict | 306 | 🟢 excellent (306 / 306) | 🟢 excellent (306 / 306) | ⏳ not told, see summary.md |
| 095-udt-method-reads-strategy-state-01 | corpus | strict | 708 | 🟢 excellent (708 / 708) | 🟢 excellent (708 / 708) | ⏳ not told, see summary.md |
| 096-udt-method-tuple-return-destructure-01 | corpus | strict | 1101 | 🟢 excellent (1101 / 1101) | 🟢 excellent (1101 / 1101) | ⏳ not told, see summary.md |
| 097-udt-method-udt-return-from-func-01 | corpus | strict | 134 | 🟢 excellent (134 / 134) | 🟢 excellent (134 / 134) | ⏳ not told, see summary.md |
| 098-udt-method-var-instance-streak-01 | corpus | strict | 1013 | 🟢 excellent (1013 / 1013) | 🟢 excellent (1013 / 1013) | ⏳ not told, see summary.md |
| 099-udt-tessellate-tuple-method-01 | corpus | strict | 426 | 🟢 excellent (426 / 426) | 🟢 excellent (426 / 426) | ⏳ not told, see summary.md |
| 100-vwap-bands-mean-reversion-2sigma-01 | corpus | strict | 241 | 🟢 excellent (241 / 241) | 🟢 excellent (241 / 241) | ⏳ not told, see summary.md |

## Tallies

| Scope | Engine | Strategies graded | Trades emitted | TV trades | excellent | strong | moderate | weak | minimal | anomaly | engine_only | n/a |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| corpus (100) | PineForge | 100 | 143,234 | 142,984 | 100 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| corpus (100) | PyneCore | 100 | 142,826 | 142,984 | 98 | 1 | 0 | 1 | 0 | 0 | 0 | 0 |
| all (100) | PineForge | 100 | 143,234 | 142,984 | 100 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| all (100) | PyneCore | 100 | 142,826 | 142,984 | 98 | 1 | 0 | 1 | 0 | 0 | 0 | 0 |

## PyneCore: non-excellent rows

| Strategy | Group | Tier | Failing gates / reason | count Δ (abs) | entry p90 | exit p90 | PnL p90 | coverage |
|---|---|---|---|---:|---:|---:|---:|---:|
| 061-pyramid-deferred-flip-close-all-01 | corpus | strong | count Δ 0.04% | 0.0422% (1) | 0.0000% | 0.0000% | 0.0000% | 100.0% |
| 086-ta-str-match-regex-filter-01 | corpus | weak | count Δ 79.58%; exit p90 0.5070%; pnl p90 241.2991%; coverage 49.7% | 79.5760% (1539) | 0.0000% | 0.5070% | 241.2991% | 49.7% |

PyneCore non-excellent rows by failing-gate set: count 1, count+exit+pnl+coverage 1.
