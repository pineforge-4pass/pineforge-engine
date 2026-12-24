# max_intraday_loss_earlier_preroll_pos_inf

A daily loss limit of plus infinity is no limit: the run completes and the entry
trades. TradingView does the same, recorded in December 2026 with this value in
cash and in percent. The sink is `set_pine_risk_max_intraday_loss`. Until then
this probe expected the failure `strategy_value_invalid`.

The raw value is `math.exp(close * 10.0)`. Every feed close is 100, so
`close * 10.0` is 1000, above log(DBL_MAX) ~709.783. The documented lowering
`math.exp` -> `std::exp` (row `math.exp()` of docs/pine_v6_coverage_detail.md) therefore
produces positive infinity on the supervisor's x86-64 double toolchain;
the setter receives positive infinity.
The expression uses a runtime series and finite literals. P0's seed
`seed/s_inf_limit/NOTES.md` also records the codegen call-table and direct
argument-forwarding evidence for this construction. No division-by-zero or
oversized-literal behavior is assumed. Toolchain execution is still pending;
a compile refusal is a construction/toolchain issue, never runtime coverage.
The paired native file has the corresponding `MAX_INTRADAY_LOSS-POS_INF` rows.

The selected window starts at bar 3. The risk statement runs at bar 0, an
EARLIER pre-roll evaluation that is discarded before the final retained
evaluation at bar 2. It acts live there and sets no limit. `run.json` pins F/T/E/N
and the selected-window options. P0's current ordinary-path driver rejects
`--report-policy` in `options`; selected-window driver integration is required
before this row can run. That rejection is not the pinned engine outcome and
must not be counted as runtime coverage. The native EARLIER-PREROLL row is
independent of the driver and toolchain.

Feed rule for i=0..39: timestamp=1736121600000+60000*i, O=100, H=101,
L=99, C=100, volume=1000+10*i. All bars are synthetic and finite. No engine,
compiler, transpiler, test or corpus was run while authoring this probe.
