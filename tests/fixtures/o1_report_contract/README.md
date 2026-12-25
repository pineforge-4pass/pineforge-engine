# Fixture of the report contract test

The eight CSV bars drive three entries: long, reverse to short, reverse to
long. The real Pine host must report two reversal closes plus the final
open-at-end row, eight processed input/script bars and eight equity points.
`summary_only.json` pins those populations and the refusal of `--report-mode`.
The fixture does not supply expected metrics computed by a replacement fold.

`test_o1_report_contract` checks that populated legacy behavior and compiles
the versioned declarations. It also implements a TEST-ONLY provider over
four explicit completed rows. It checks by-index values, bounded pages,
forward/backward row order (including ties and nonmonotonic exit times), the
newest-row tail barrier, exact floating bits, early stopping,
invalid/overflowing ranges and bounded text bytes. The two directions produce
different known PnL folds, so a forward scan cannot substitute for backward.
The provider is a consumer check, not a storage/memory proof.

`o1_report_legacy_provider` builds the same real
strategy as a module. Its exact `legacy.exports` allowlist hides all newer
entry points, keeping it a genuine legacy provider when runtime support lands.
The transport test first checks the full report and the eight actual callback
timestamps, then gives `--report-mode` with each of the three modes. The
program has no such option, so each request is refused as an unknown option
before any callback. A missing provider or a full/empty success report fails
the test; there is no skipped/xfail route.

The tests fail for their named reasons against older code:

1. Against headers without `pineforge-report/v1` the C++ test doesn't compile:
   `unsupported report mode: SUMMARY_ONLY (pineforge-report/v1 declarations absent)`.
2. Against headers that have `report_mode.h` but not `report_pages.hpp` it says
   `O1 report visitor declarations absent (round-2 report_pages.hpp required)`.
3. A runner that still has `--report-mode` runs the request for `FULL` instead
   of refusing it.

The CTest rows are `test_o1_report_contract` and
`test_o1_report_mode_unsupported`. The latter
is a Linux source-layer integration row; sanitizer/coverage profiles do not
load the ordinary Python-process module.

A correct refusal is not evidence that summary execution works.
