# Report schema {#report_schema}

@tableofcontents

`pf_report_t` is the legacy backtest payload. This page maps each field to its
meaning and units, and defines the opt-in `pineforge-report/v1` envelope for
FULL, SUMMARY_ONLY and STREAMED reports. Native C++ mode selection and
envelope reads are implemented, subject to the eligibility and completion
limitations below. A run can also leave the printed report and all of its rows in
one small binary file: see [The result file](@ref result_file).

@see #pf_report_t for the verbatim struct declaration.

The published engine/codegen **1.6.0** image declares selected-window contract
revision `1.3`. The published 1.5.0 image declared `1.3-parity` (earlier
images carried no revision member), the 1.6.0 image declared `1.3` without a
completeness proof, and engine 1.6.1 (released, no hub image) declares
`1.3-parity`; from 1.6.2
the image declares `1.3` again, now with the completeness
proof: the section-4 producers and manifest are
present, value ownership is `complete`, and it emits the four typed codes
(`strategy_value_invalid`, `engine_command_value_invalid`,
`report_result_invalid` and `report_post_execution_failed`). A build declaring
`1.3` pairs only with a `complete` receipt; `1.3-parity` remains the parity
build's literal, and a tuple holding both is invalid.
The `--capabilities-json` probe's
`capabilities.selected_window_contract_revisions` is `["1.3"]` for a
supported runtime and `[]` otherwise. The declaration lives in that capability
record; the selected-window wire version remains 1, the phase version 1 and the
legacy selected fingerprint/schema version 2. Explicit report modes use the
independent envelope version 1 and fingerprint/schema version 3 described
below.

## Top-level layout

```c
typedef struct pf_report_s {
    /* Trades */
    int             total_trades;
    pf_trade_t*     trades;
    int             trades_len;
    double          net_profit;

    /* Bar processing counts */
    int64_t         input_bars_processed;
    int64_t         script_bars_processed;

    /* Security diagnostics */
    int64_t         security_feeds_total;
    int64_t         security_complete_total;
    int64_t         security_partial_total;

    /* Bar magnifier diagnostics */
    int64_t         magnifier_sub_bars_total;
    int64_t         magnifier_sample_ticks_total;

    /* Timeframe metadata */
    int             input_tf_seconds;
    int             script_tf_seconds;
    int             script_tf_ratio;
    int             needs_aggregation;
    int             bar_magnifier_enabled;

    /* Per-security feed/eval counters */
    pf_security_diag_t* security_diag;
    int                 security_diag_len;

    /* Per-bar trace records */
    pf_trace_entry_t*   trace;
    int                 trace_len;
    const char**        trace_names;
    int                 trace_names_len;

    /* Computed trading metrics (ABI v2) */
    pf_metrics_t        metrics;

    /* One point per script bar, at the last fill or otherwise the close (ABI v2). */
    pf_equity_point_t*  equity_curve;
    int64_t             equity_curve_len;   /* NOTE: int64, not int */

    /* Per-report-point broker-state hash (ABI v4; a bare native host records
     * it under NativeReportPolicy::KernelRecorded; NULL / 0-length when the
     * switch is off or no report point exists) */
    uint64_t*           broker_state_hash;
    int64_t             broker_state_hash_len;
} pf_report_t;
```

@note The `metrics` / `equity_curve` fields were appended in **ABI
version 2** (`PF_ABI_VERSION`). `pf_report_t` is caller-allocated, so
consumers must check `pf_abi_version() == PF_ABI_VERSION` before running.
The value is 10 in v2.0.0; it was 7 in v1.16.0, 6 in v1.15.0, 5 from v1.8.0, and 4 in
earlier 1.x releases. A v0.13.1 `.so` answers 3. A `.so` with no
`pf_abi_version` symbol is ABI v1 and predates these fields.
<!-- expectation corrected: 7 -> 10, because the order machine, native margin
notice and pending order mirror require a rebuild. -->
**ABI version 3** appends `pf_trade_t::open_at_end`, the range-end close
flag; a v2 reader would misindex the trades array. **ABI version 4**
appends `pf_report_t::broker_state_hash` / `broker_state_hash_len`; a v3
reader's struct is 16 bytes too small. **ABI version 5** requires rebuilding
strategy libraries for the 1.8.0 native order layouts; it preserves the C
report and trade layouts.

## Report replay extension {#report_replay}

The `docker/run_json.py --report-replay` option adds one top-level
`replay` object to the ordinary JSON route. The object is additive and keeps
this key order:

| Key | JSON type | Meaning |
| --- | --- | --- |
| `initial_capital` | finite number | Effective capital operand used by the run's equity expressions. |
| `pointvalue` | finite number | Effective symbol point value used by the run. |
| `net_profit_sum` | finite number | Final raw realized P&L of every booked cut, excluding capital and terminal report rows. |

The namespace is absent when the option is absent. An enabled
zero-trade run carries a genuine `net_profit_sum` of `0.0`; a consumer must
not treat a missing namespace as zero. The three leaves are validated as
finite numbers alongside the existing report result values.

The sink option
`docker/run_json.py --report-replay-sink PATH` negotiates a separate
`pf-report-replay/v1` companion stream. Its S record is exactly
`["S", initial_capital, pointvalue, net_profit_sum]`, with one completed S
record per run. The companion has its own count, SHA-256, trailer, and EOF
verification. A sink-bound companion must carry a transport-only
`base_sha256` binding to the verified primary sink receipt. The existing
`pf-report-sink/v1` reader and primary bytes remain unchanged; an injected S
record is rejected by that reader.

Each annotated trade also has `settlement_index` and `recut`; each equity
point has `settlement_count`, `net_profit_sum`, `equity_basis`, `equity_term`
and `open_fee_sum`. The last one is what the open lots have paid at their
entries, in a converted script and in a native run that sets both
`NativeRunSpec::ten_digit_money` and `NativeRunSpec::report_entry_fee_when_paid`.
In every other run it is zero. The companion carries one R per T and one Q per E. See
[settlement and equity replay](report-replay-rq.md) for the fixed layouts,
applicability, source operands, exact binary64 fold and unavailable verdict.
The primary sink's schema, descriptors, counts and receipt stay independent.

The C ABI carrier is the append-only nonvirtual accessor
`strategy_net_profit_sum(pf_strategy_t)`. It returns the raw realized
accumulator and does not grow `pf_report_t`, `pf_trade_t`,
`pf_equity_point_t`, or any existing receipt layout. The replay extension
was introduced under ABI 5. `strategy_report_pointvalue` returns the engine's effective pointvalue.
Before running, `strategy_set_report_replay_v1(s, path, run_id)` installs the
separate companion; a NULL path disables it. These exports are feature-probed,
and enabling replay on a library without them fails library admission.
Array JSON uses a private companion during assembly; its file is removed
after output. `--report-replay-sink PATH` retains the caller's companion.
For a named or fd primary sink, supply that persistent companion path.
The jailed profile's existing prohibition on report paths also applies to
the companion; this path-based replay interface uses the unjailed profile.

The OFF path maintains no replay counter or history and writes no companion.
The two-build C4 check compares complete OFF JSON and primary bytes against
the pre-change build; parsed-object equality is insufficient.

## Versioned report modes {#report_modes_v1}

The full contract is
[O1 report contract](../design/o1-report-contract.md). Include
`<pineforge/report_mode.h>` for the C-compatible data declarations. Native C++
clients use `ReportMode`, `ReportEnvelopeV1`,
`BacktestEngine::set_report_mode_v1` and
`BacktestEngine::fill_report_envelope_v1`. C/ctypes clients access the envelope
through an explicitly negotiated provider bridge.

| Mode | Metrics and summary scalars | Resident sequences | External sequences |
| --- | --- | --- | --- |
| FULL (`0`) | Existing values/bits | Existing owning arrays unless a recording control omits that sequence | None through the explicit FULL envelope |
| SUMMARY_ONLY (`1`) | Exact metrics require an eligible presentation/replay provider. The resident-curve fold matches all four FULL metric blocks on hosts without presentation overrides and without an execution observer, configured or admitted selection window, or observed phase | No arrays in the returned report; execution retention uses the controls below | None |
| STREAMED (`2`) | Same values/bits subject to the presentation gap below | None in envelope | Complete enabled sequences, in existing report order, through a sink written in bounded windows (the sink file grows with the run) |

The existing sink-v1 route remains supported. Explicit FULL conflicts with an
installed sink; STREAMED requires one; SUMMARY_ONLY conflicts with sequence-sink
capture. FULL is an owning-array
compatibility action and makes no fixed-memory claim. SUMMARY_ONLY must not
allocate full arrays and delete them after reporting.

`set_report_mode_v1(SUMMARY_ONLY)` selects the returned report shape. By
itself it retains the ordinary equity history and does not disable trace,
hash or output recording. It makes no fixed-memory guarantee for execution.
Bounded summary recording also requires both independent controls before
the next run:

- `set_equity_report_mode(ReportMode::SUMMARY_ONLY)` keeps the held equity
  point and fixed metric folds instead of the curve or a private curve tape.
  It cannot be combined with an execution observer; the setter refusals are
  described below.
- `set_optional_report_mode(report_sequence::ReportMode::SummaryOnly)`
  omits the resident trace/name, broker-hash and output row/event histories.

Check every setter's status. These recording controls are necessary for
bounded summary storage; they do not supply the exact presentation adapter
or second replay required by the O1 contract. A provider must establish those
capabilities before certifying a complete exact summary. Script-readable
historical trade storage is separate from report capture.

Without a sink, `PineStrategyHost` refuses explicit SUMMARY_ONLY with
`PF_REPORT_MODE_REPLAY_UNAVAILABLE` (`-5`). With a sink installed, it refuses
explicit STREAMED with `PF_REPORT_MODE_CONFLICT` (`-4`): its whole-array
presenter has no exact non-FULL adapter. The general sink conflicts still
apply, so SUMMARY_ONLY with a sink also returns `-4`. Rejection preserves the
previous report mode; the legacy FULL sink route remains supported.
Without a sink, pending selected-window or observer capture makes
`set_report_mode_v1(SUMMARY_ONLY)` return `-5`. If SUMMARY_ONLY is already
selected, a non-null observer registration returns `-2`. A selected window
configured afterward is accepted by the setter, but the run fails closed and
publishes no report: with the begin refusal (see the begin paragraph below) at
begin with `report_mode_unsupported`, before any callback or bar; without it, a
run with trades fails with `engine_invariant`: `summary trade metrics differ
from the logical trade count`.
An envelope read refuses with `-5` only for an admitted capture; a pending
window configures the next run. With no run, that read returns
`PF_REPORT_MODE_ACCEPTED`, `metadata.complete == 0`, and no report payload.
STREAMED without a sink returns `-4`.

The legacy equity control also refuses observer + SUMMARY_ONLY in both call
orders: registering an observer while legacy SUMMARY_ONLY is pending returns
`-2`; selecting legacy SUMMARY_ONLY while an observer is registered returns
`PF_REPORT_MODE_REPLAY_UNAVAILABLE` (`-5`) without changing the pending mode.
Clearing the observer remains allowed when quiescent. Switching the pending
legacy mode to FULL allows registration even if a past run's active mode was
SUMMARY_ONLY. Selected-window capture with legacy SUMMARY_ONLY fails closed
with a typed run failure and publishes no report (`engine_invariant` when its
report view is unavailable; `report_mode_unsupported` at begin once the begin
refusal is present).

The new data layout wraps the ABI-4 payload rather than growing it:

```c
typedef struct pf_report_sequence_v1 {
    int64_t  logical_count;
    uint32_t captured;       /* 0/1; an empty captured sequence still has 1 */
    uint32_t external;       /* 0/1; implies captured == 1 */
} pf_report_sequence_v1;

typedef struct pf_report_metadata_v1 {
    uint32_t struct_size;    /* sizeof(pf_report_metadata_v1) == 128 */
    uint32_t version;        /* PF_REPORT_ENVELOPE_VERSION == 1 */
    pf_report_mode_v1_t mode; /* fixed-width uint32_t */
    uint32_t complete;       /* 0/1; independent of every logical count */
    pf_report_sequence_v1 trades;
    pf_report_sequence_v1 equity_curve;
    pf_report_sequence_v1 broker_state_hash;
    pf_report_sequence_v1 trace;
    pf_report_sequence_v1 trace_names;
    pf_report_sequence_v1 output_rows;
    pf_report_sequence_v1 output_events;
} pf_report_metadata_v1;

typedef struct pf_report_envelope_v1 {
    pf_report_metadata_v1 metadata;
    pf_report_t report;      /* unchanged ABI-4 payload at offset 128 */
} pf_report_envelope_v1;
```

Initialize metadata's `struct_size` and `version` before a versioned native
read. `PF_ABI_VERSION` is 10. Passing an envelope to a legacy report function
is invalid. Free the embedded payload with the existing report free operation;
the caller owns the envelope. Bounded per-definition security diagnostics
remain in the payload in all modes.
<!-- expectation corrected: 9 -> 10, because the order machine, native margin notice and pending order mirror require a rebuild. -->

Each `logical_count` counts final records from the authoritative pass once,
regardless of capture. In SUMMARY_ONLY every sequence has `captured=0` and
`external=0`. In FULL an enabled, retained sequence has
`captured=1, external=0`, even when empty. A sequence omitted by
`set_equity_report_mode(ReportMode::SUMMARY_ONLY)` or
`set_optional_report_mode(report_sequence::ReportMode::SummaryOnly)` instead
has `captured=0, external=0` in FULL, with its logical count unchanged.
STREAMED keeps `captured=1, external=1` for enabled sequences even when their
resident history is omitted, because the sink still emits their records.
Disabled optional sources have count/flags zero. Thus omitted equity and a
successfully captured empty curve are distinguishable. `complete=1`
additionally requires successful execution
and report validation, matched replay witnesses where needed, and a complete
STREAMED sink receipt. Lengths and counts never prove completion.

`report.total_trades` and `metadata.trades.logical_count` both contain the
logical T, including terminal open-at-end rows. `report.trades_len` is the
resident length; it is zero in SUMMARY_ONLY and STREAMED even when T is
positive. Likewise `metadata.equity_curve.logical_count` counts logical
presented points while `report.equity_curve_len` describes only the resident
array. The latter is zero in SUMMARY_ONLY and STREAMED. Ordinary completed
KernelRecorded reports have one logical point per script bar; selected
reports have M+1, including the anchor.

With equity-summary recording, report assembly freezes a presented first-pass snapshot.
When the return-count guards require a second pass, Sharpe/Sortino remain NaN and the envelope's `complete` stays zero until a matching `EquityRatioResult` is installed through `install_equity_ratio_result`.
The engine does not start a replay from either setter or from an envelope read.
Installation checks the frozen equity snapshot, including its ordered point witness; it does not establish the O1 contract's separate trade and continuation witnesses for a provider.
An exact replay provider must satisfy all those requirements and suppress outward observer, alert and sink side effects during replay.
Repeated report reads do not rerun execution callbacks.
Nonreplayable hosts/presenters require an exact adapter or an explicit refusal; no metric may be silently omitted.
With ordinary equity recording, `set_report_mode_v1(SUMMARY_ONLY)` folds the curve in place; the curve stays resident in the engine.
On hosts without presentation overrides and without an execution observer, configured or admitted selection window, or observed phase, all four metric blocks are bit-identical to FULL, including Sharpe/Sortino.
SUMMARY_ONLY's resident-curve fold skips `present_report`; FULL presents, while STREAMED's scratch-curve route presents the held tail with zero trade rows.
An eligible Pine terminal quote can date the last equity point without replacing its price. Report net already deducts paid entry fees before presentation.
This is the gap behind the `PineStrategyHost` refusals above; capture refusals are described in the admission, legacy-control and begin paragraphs.

A host that takes a report mode from its caller must refuse it before execution
when no provider can return it: `report_mode_unsupported`, args
`{"mode":"SUMMARY_ONLY","contract":"pineforge-report/v1"}` for that request,
and diagnostic `unsupported report mode: SUMMARY_ONLY`. It must never return
FULL, accept an empty legacy array as evidence, or ignore the requested mode.
The native kernel also refuses begin with that code and args (its diagnostic
begins `unsupported report mode: SUMMARY_ONLY`) when the v1 report mode or
pending legacy equity mode is `SUMMARY_ONLY`, an observer or selected window is
configured, and no report sink is enabled. The refusal precedes callbacks and
bars. Drop the window or the observer, or select `FULL`; bounded capture uses
`STREAMED` with a sink.

`run_json.py` has no option for a report mode: its report is the full one and has none of
these keys; they appear only on a host that fills the v1 envelope (C++ `fill_report_envelope_v1`).
On such a host the JSON includes `report_contract: "pineforge-report/v1"` and `report_capture`,
containing `version`, the mode name, `complete`, and all seven sequence objects above. Flags become
JSON booleans; `struct_size` is C-only. Existing metric keys, including `sharpe_tv` / `sortino_tv`,
remain. Empty arrays in SUMMARY_ONLY always accompany this explicit capture metadata. STREAMED JSON
may serialize complete sequences through bounded iterators.

Explicit modes there also add `report_contract`, `report_mode`, and `sequence_capture` to
`applied_runtime` and fingerprinted `provenance.runtime`. `sequence_capture` is false for
SUMMARY_ONLY and true for FULL/STREAMED. Both `fingerprint.version` and
`fingerprint.provenance.schema_version` become **3**. These policy/version bytes change the
canonical provenance token and digest; legacy fingerprint byte identity is not promised. Legacy
invocations keep their existing envelope/fingerprint behavior. Execution identity and broker/source
hash leaves retain their existing definitions.

### Value/page/visitor readers {#report_readers_v1}

`<pineforge/report_pages.hpp>` declares the single C++ reader family in
`pineforge::report`; it uses the modes/envelope above. `TradeSourceV1::at`
returns an exact `TradeRowV1` value. `read_page` copies into caller-owned
bounded buffers; `visit` walks a logical range forward and `visit_backward`
walks the same range newest logical row first, including tied/nonmonotonic
exit times. `TradeTextV1` selects IDs/comments for byte-exact bounded reads.
Callbacks receive detached values; no API returns a reference or pointer into
a resident page that may be retired. Invalid ranges/buffers and backing
failures fail explicitly.

`EngineReportTradeSourceV1` in `<pineforge/trade_text_source.hpp>` reads the
finished report of a `BacktestEngine` in this way: the closed trades, then the
range-end rows. It borrows the engine, so use it only while the engine lives
and nothing changes it.

The library hands out no equity points in this way. They are in the report's
`equity_curve`.

The [reader contract](../design/o1-report-contract.md#o1_report_readers_v1)
defines lifetimes, half-open ranges, backward traversal, cancellation and
errors. The readers add no C export, mode or envelope-version change.

## What to show ahead of the figures {#report_read_first}

A run can end well on facts that make its figures wrong, and nothing in the figures shows it.
Then the JSON report of `pineforge-run` and of `docker/run_json.py` has `read_first` right
ahead of `summary`: an array of whole sentences. **Whoever shows figures of a report shows
these sentences first.** Each of them stands word for word as `args.hint` in one entry of
`/diagnostics/warnings`. There a program finds its `code` and, as `args.write`, the line that
the sentence says to write. Today the one such code is `session_cut_at_midnight`, described
below. Any other run has no such field, and it is not part of the fingerprint.

## Selected-window/v1 named-sink JSON {#report_selected_window_named_sink_v1}

`--report-policy selected-window/v1 --report-sink PATH --run-id ID --spill-dir DIR`
is an accepted combination on a sink-v1 library. It returns the selected
report projected to summary JSON, with complete sequences in the named sink.
The [selected-window named-sink contract](../design/o1-report-contract.md#o1_selected_window_named_sink_v1)
defines the file header, record types, ownership, spill directory and failures.
This transport is independent of the native SUMMARY_ONLY mode.

The existing pin is
`tests/test_run_json_selected_sink.py::test_selected_named_sink_yields_the_summary_projection`;
it compares the full projection with and without requested outputs.

The top-level JSON fields are listed in emitted order, followed by the two
omitted arrays:

| Field | JSON type | Presence and meaning |
| --- | --- | --- |
| `engine` | string | Present: `"pineforge"`. |
| `input` | object | Present: the selected run's evaluated chart metadata. |
| `applied_inputs` | object | Present: applied strategy inputs. |
| `applied_overrides` | object | Present: applied strategy overrides. |
| `applied_runtime` | object | Present: selected runtime settings, including the same `report_window` object; `outputs: true` when requested. |
| `elapsed_seconds` | number | Present: elapsed run time. |
| `read_first` | array of strings | Present only where the figures can mislead: [what to show ahead of them](@ref report_read_first). |
| `summary` | object | Present: all summary scalars listed below. |
| `diagnostics` | object | Present: processed-bar/magnifier diagnostics, `run_profile`, `scratch_arena_jailed`, optional arena size counters, and `phase_timing`. |
| `report_sink` | object | Present: the six-member reference below, replacing `trades` at its position. |
| `metrics` | object | Present: complete `all`, `longs`, `shorts`, `equity` metric blocks. |
| `report_window` | object | Present: unchanged selected-window metadata, also in `applied_runtime` and `fingerprint.provenance.runtime`. |
| `report_shape` | object | Present: unchanged `full/v1` description using logical sink point/trade counts. |
| `outputs` | object | Present only with `--outputs`: exactly the six retained members below. |
| `fingerprint` | object | Present: selected fingerprint with `version == 2` and `provenance.schema_version == 2`. |
| `trades` | array of objects | Absent: replaced by `report_sink`; all trade records remain in the file. |
| `equity_curve` | array of objects | Absent: dropped from the JSON; all equity records, including the selected anchor, remain in the file. |

These omissions are a projection rule, not truncation or empty-array
sentinels. Metrics and logical counts retain their selected-report meaning.

Every successful executed `run_json.py` report includes these additive
diagnostics, for ordinary and selected runs, with arrays, a named sink, or
an FD sink's small stdout report:

| JSON pointer | JSON type | Meaning |
| --- | --- | --- |
| `/diagnostics/run_profile` | string | Exactly `"unjailed"` or `"jailed"`: the effective profile frozen at startup, after the CLI override of `PINEFORGE_RUN_JSON_PROFILE`. |
| `/diagnostics/scratch_arena_jailed` | boolean | `true` only when the host used the jailed profile and native arena admission succeeded; `false` for unjailed runs, including runs with an attached arena. |

The fields are appended in that order after the existing arena diagnostics,
when available, and before later timing fields. Capabilities, validation-only
documents and failures carry neither field. Arena sizes and
`PF_SCRATCH_ARENA_JAILED` do not determine this marker.
It records the checked host profile and a successful native admission;
it is not independent proof of an OS jail or a fresh backend observation at
report time. On Linux admission checks the retained sealed-memfd backend;
off Linux admission accepts any attached arena.

Consumers requiring this host policy must check the exact string `"jailed"`
and boolean `true`, refusing absent, unknown or wrong-type values.
The replay converter retains valid supplied fields and reads older reports
without them, without inferring a profile or successful admission.
These diagnostics leave sink wire and fingerprint versions unchanged.

`/diagnostics/list_limits` is an object. It is present only when the arrays,
matrices or maps of the script don't end at [their default](@ref memory_script_ends).
It has an integer for each such end, with 0 for no end: `array_elements`,
`matrix_elements` or `map_pairs`. `applied_runtime` has the same object, so it is
also in `fingerprint.provenance.runtime`.

`/diagnostics/syminfo_metadata_ignored` is an array of strings. It is present only when a
symbol's record has names inside its `syminfo_metadata` that set nothing there, such as
`session_holidays`. For the chart that object takes numbers alone, and not `mintick`, `pointvalue`,
`qty_step` and `mincontract`: with a price step inside it the run counts in steps of 0.01 all the
same. For another symbol it takes texts, too, but not the fields that the record itself has to name,
such as `type`, `session` and `mintick`. In neither does it take a list or an object. Write these
names beside `syminfo_metadata`: until then the run goes on without them. A name of another symbol
has that symbol in front of it, such as `EXCHANGE:B session_holidays`. What the record itself names,
too, isn't in the array, nor are `null` and an empty text, which leave a setting out.
`EXCHANGE:B symbol_calendar_days` stands there wherever the record of that symbol lists its trading
days one by one: that form counts for the chart's symbol alone, so the run goes on without the list.
Name all days off of the other symbol in `session_holidays`, also those of the same year ahead of its first
bar, such as 1 January, or all its trading days in
`session_calendar`, one `open_ms,close_ms` pair per line. The screen (stderr) says the same once for
each symbol. The array is not part of the fingerprint.

`/diagnostics/price_step_not_given` and `/diagnostics/price_step_too_coarse` are objects with the
`price_step`, the `price` and the `time_ms` that the run warning of the same name has in its `args.found`
(see below). They are present only where that names a price. They are not part of the fingerprint.

`/applied_runtime/market_profile` is an object. It is present only for a run with
`--market-profile` ([The facts of a market](@ref market_facts)), and it is also in
`fingerprint.provenance.runtime`:

| Member | JSON type | Meaning |
| --- | --- | --- |
| `name` | string | The name of the profile. |
| `words`, `checked`, `days_off_until`, `source` | string or null | What the profile says of itself: which market it is, the day on which it was checked, the last day that its days off cover, and where its facts come from. |
| `sha256` | string | The check sum of the profile's file. |
| `set_over_it` | array of strings | The profile's names that your own values have taken away, whole or in part. |
| `days_off` | string | Whose list of days off the run had: `"profile"`, `"own"` for one of your own, or `"none"`. With `"none"` a live run counts each weekday as a trading day; over history the bars of most markets show the days off, but not those with some hours of trading (`holidays_counted_as_days`). `/diagnostics/notes` says so and what to do, unless the market trades round the clock. |
| `session_corrections` | object | From whom the dates with hours of their own are, each date as yyyymmdd. `profile` lists those of the profile that count, `own` those that you have named, and `set_over_it` the dates of the profile, its days off among them, on which your word counts. |

The host queries optional per-run diagnostics after report assembly and before
strategy release for ordinary and selected runs. Cache counters require
`pf_report_cache_stats`; warnings require `strategy_get_run_warnings`. What the
converter warns of is handed to the host with the run:

| JSON pointer | JSON type | Presence and meaning |
| --- | --- | --- |
| `/diagnostics/cache_resident_bytes` | integer | Present only with the getter and a positive allocation bypass count, together with the bypass fields: current live command-cache control/slabs plus the ledger's fixed workspace, allocated private directory and entry pages, each counted once. Separate from arena claims and backing-file bytes. |
| `/diagnostics/cache_bypass_reason` | string | Present only with a positive bypass count; exactly `"alloc_failed"`. |
| `/diagnostics/allocation_bypass_count` | integer | Present only when greater than zero: the admitted run's total optional command-slab and ledger-directory/page allocation bypasses, including released command owners. Repeated reads of a sticky bypass do not add events. |
| `/diagnostics/warnings` | array of objects | Present only when the getter returns a nonempty valid warning list. Each element has `code` (string) and `args` (object), in engine order. For `request_timeframe_not_multiple`, `args` holds `input_tf` (feed timeframe string), `requested_tf` (requested timeframe string) and `sec_id` (integer site identity). |
| `/diagnostics/converter_warnings` | array of objects | Present only when the container has converted a `strategy.pine` for this run and the converter warned of something in it. Each element has `code` (string), `line` and `column` (integers, counted from 1), `message` (string) and `hint` (string or null), as the converter gives them and in the order of the script. An element with `library` (string) has its place in a library that the script imports, and `library` names it. These come last. |
| `/diagnostics/notes` | array of strings | Present only when there is something to say about the chart or a file beside it, in plain words. Today it has one sentence for a chart without a volume on any bar: volume is na there, and TradingView writes it only when the volume is shown on the chart. For another symbol's file one sentence tells how many of its rows have a price of 0, and for each file beside the chart one tells in how many the open or the close lies outside of the high and the low; both name the first row. Another one comes when a market profile has no days off in it, or when they end ahead of the last bar. The last one names the market's other profile, where there are two: one for the regular hours alone, and one with the early and late bars, too. It stands beside the warning `bars_outside_named_hours` or `no_bars_outside_regular_hours`, and with the second profile on every chart of days or longer; not where you have named the hours yourself. The screen (stderr) says all of them but the first, too. |

The timeframe warning covers same-symbol `request.security` sites only;
other-symbol sites have their own exact-timeframe rules. A site whose requested
timeframe is empty at setup is not warned. The bare `run(bars, n)` overload warns
too, except over a single bar, which tells no timeframe. Since 1.14.0,
the engine can use host-supplied bars for a higher fixed timeframe that is not
a multiple of the chart timeframe. The warning still describes the requested
timeframe's relationship to the evaluator's feed timeframe; within the day providing native
bars does not suppress it. A request for days, weeks or months does not warn where the
exchange's own bars give its prices: those of its timeframe, or those of a day for a week or a month.

`request_bars_not_loaded` warns once for each `request.security` or
`request.security_lower_tf` of the chart's symbol that is finer than every bar the
run was given. The value is `na`, the array is empty, and the run goes on. `args` has
`symbol`, `requested_tf`, `input_tf` (the finest bars given) and `hint` (a sentence on
how to hand finer bars in), all strings, and `sec_id` (integer).

`currency_conversion_rate_unavailable` also warns when a `request.currency_rate`
call using `ignore_invalid_currency` returns `na` because it could not read a
rate. It warns, too, when that call inside `request.security()`, or a request with
`currency =`, gives `na` for a bar that opened before the first rate of its pair.
A run reports this once, for the first such request. The 1.14.0
`strategy_convert_identity_or_warn` helper uses the same
code once per generated `strategy.convert_to_account` or
`strategy.convert_to_symbol` call site when no rate is available: it returns
`na` on a bar before the first rate of a supplied pair, and the input
value otherwise. In both cases `args` are those of the run failure of the
same name: `function`, `reason`, `from`, `to`, `account_currency`,
`symbol_currency` (strings) and `time_ms` (integer, in Unix milliseconds).

`order_size_not_counted` warns that an entry or a plain order of a script was dropped,
at its call or at its fill: its size is too large to count together with the lots and
orders that are there. A run
reports this once, for the first such order, with `function` (`strategy.entry` or
`strategy.order`) and `id` (strings) and `time_ms` (integer, the opening time of
the chart bar in Unix milliseconds) in `args`.

`entries_not_paid_for` warns that the account couldn't pay for an entry or a plain order, so
that it was refused whole: at its call, or at its fill, where the price stood higher than the
money at the call reaches. Without this warning a run with 0 trades looks as if the script had
never found a moment. A run reports it once. `args` holds `entries` (integer), how many there
were, and `of_entries` (integer), how many had asked for their money. Of the first one that was
refused it holds `time_ms` (integer, the opening time of its chart bar in Unix milliseconds),
`needed` (number), the money for the units that it would have opened, and `available` (number),
the money that was free for them, both in the account's currency. `hint` (string) says what to
do: use a smaller size, more `initial_capital` or, if the market has one, a lower margin rate. A
size of 100 percent of equity leaves hardly any room for an opening above the price of the call.
There more capital doesn't help, but a smaller percentage does. The report has this warning after
the first such entry. The screen (stderr) of `pineforge-run` and `docker/run_json.py` says it only
where more than half of the entries that asked were refused.

An entry or a plain order asks for its money once, at its call or, in a native program without
`money_at_call`, when it opens. A close never asks, nor does an order that something else stops:
`pyramiding`, a limit of `strategy.risk`, or a margin of 0 on one side alone. A size below the
smallest quantity asks for no money either. `entries_below_smallest_quantity` tells of these. An
entry that loses only a part of its units isn't refused, for the rest of them trades.
Where a script calculates several times on one chart bar (`calc_on_order_fills`,
`calc_on_every_tick`), it repeats its calls. The calculation with the most of them counts for
that bar, and so does the one with the most refusals, together with the fills of its orders. A
live run goes on counting. In a native program each request counts.

`entries_below_smallest_quantity` warns that an entry or a plain order of a script opened
nothing, because its size came to less than the smallest quantity that the symbol trades. That
can be a size in percent of equity or in cash, such as 1,000 for a contract worth 5,000, or a
size that the script has worked out itself. A run reports it once. `args` holds `entries`
(integer), how many there were. Of the first one it holds `time_ms` (integer, the opening time of
its chart bar in Unix milliseconds), `quantity` (number), what its size came to, and
`smallest_quantity` (number), what it would have taken at least. `hint` (string) says what to do:
use a larger size, more `initial_capital` or a symbol that trades in smaller quantities.

Such an entry still closes a position on the other side, and like every call it takes away an
older order with its ID. A size of 0 isn't counted, nor is an entry that something else stops:
`pyramiding`, its direction or a limit of `strategy.risk`. Several calculations on one chart bar
count as above, and a live run goes on counting. A native program learns it from its own order,
which ends at its turn with `TermsUnresolved` (@ref native_engine).

`closes_count_as_one` comes from a C++ program built on `PineStrategyHost`, never from a
converted script. Two of its calls of `strategy_close` without a number of their own, the
last argument `callsite_token`, have named the same entry, and the first still waited for its
trade when the second came, mostly in the same calculation. They are one close: the second
takes the place of the first, and less is closed than the two ask for. A half twice closes
one half. With `close_entries_rule = "ANY"` the second also gets no more than the first has
left over: 30 percent and then all close 70 percent, and all twice closes nothing. Send one
close for all that is wanted. Numbers don't help there: with `"ANY"` they can close even
less, and with `"FIFO"` two closes that ask for more than the entry holds take the rest from
another one. Closes of different entries need no number, each of them trades. If you carry a
Pine script over by hand, number its written `strategy.close` lines from 1 and give the same
number to all closes of one written line. In one calculation only the last of these trades
with `"FIFO"`, as on TradingView. Number all closes of a program or none, else one can take
the place of another. A run reports the warning once, for the first such call, with `entry`
and `hint` (strings) and `time_ms` (integer, the opening time of the chart bar in Unix
milliseconds) in `args`. It is silent when the second call ends all that is held of its
entry, and in the notice of a fill, where a close learns only at its own turn how many units
it gets.

`entry_served_by_earlier_close` comes from such a program with
`close_entries_rule = "ANY"`, where a close takes units from an entry only once. A call
without a number has closed a part of the entry, so the next one closes nothing of it, on
whatever bar it comes; 1.16.0 closed a part of the rest each time. To leave in steps, give
each step a number of its own, 1, 2, 3, and begin at 1 again with the next entry. Don't let
the number rise from entry to entry: each of these closes stays at work until a trade of that
entry is closed whole, and takes its share of every one that opens before. A run reports this
once, for the first such call, with `entry` and `hint` (strings) and `time_ms` as above in
`args`.

`session_days_not_named` is about the hours of the chart's symbol, or of another symbol
that the script requests, for example
`1900-0745,0830-1320`: the night before the day comes first, a comma splits the
two, and no days are named. Friday's evening and Sunday's are then both open, and a
live run gives Monday's bar of a chart of days the time of Friday's evening. Name the
days, as in `1500-0500,0845-1345:23456`. If the market trades the night before Monday on
Sunday evening, its bars show that (@ref timeframes). Then the sign between the two parts
says how a chart within the day counts its bars. For corn and soybeans write `U`, as in
`1900-0745U0830-1320:23456`: the bars count on from the night into the day, as on TradingView,
and an hour opens at 7:00, 8:00 and 9:00. Keep the comma only for a file whose bars begin anew
behind the break, with an hour at 8:30 and at 9:30. A run reports this
once: for the chart's hours at its start, else for the first such requested symbol.
`args` holds `session` (string): the chart's hours as the run's settings show them,
those of a requested symbol as written.

`dates_named_by_day_session` appears once when dates are told in `session_holidays` or
`session_corrections` and the text of the hours has the night behind the day session, for
example `0845-1345,1500-0500`. Such a night opens the next trading day (@ref native_engine,
"Session strings"), so a date is that of the day session. Up to 2.0.2 it was the one on which
the night behind that session ends: a Thursday off had Friday's date, and a Friday off had
Monday's. Check these dates once. With the night first in the text, `1500-0500,0845-1345`, the
hours are the same and the warning doesn't come. It is about the chart's symbol, or else about
the first such symbol that the script requests, and it changes no value. `args` holds `hint`
(string), what to do, and `session` (string), the hours as above.

`session_cut_at_midnight` appears once, at the start of a run, when the hours cut a night at
midnight, as in `0000-0500,0845-1345,1500-0000`: one part ends there (`0000`, `2400` or `2359`),
another one begins there, and the market rests between two other parts. Tables that list a
market's hours by the day of the calendar have them so. The text says just that, and the run goes by
it: each calendar day is a trading day. With the day written first, as in
`0845-1345,1500-0000,0000-0500`, the evening counts for the day in front of it. If your market's
evening belongs to the next day, every day, week and month has other bars than the exchange's
then, and beside its own files a request can show a price before it was there. Write the night
in one piece and in front of the day: `1500-0500,0845-1345`. If your market's day does end at
midnight, the values are right.

The warning is about the hours of the chart's symbol, or else about the first such symbol that the
script requests, and it changes no value. It doesn't come on the types `forex` and `cfd`, whose day
can end at midnight, nor where the hours say themselves to which day an evening belongs: with the
night in one piece, with the evening written first, with an `F`, or with entries for single weekdays
or dates (`|` and `#`). It never comes for the hours that a script writes into `time()`.
`args` holds `hint` (string), what is wrong and what to write; `session` (string), the hours as
above; and `write` (string), that line alone, made of the hours that you gave: the two halves of the
night become one part, which goes to the front, and the others keep their order. The named days
stay, but for a single Saturday or Sunday beside Monday to Friday, which the whole night doesn't
need. For a symbol that the script requests, `symbol` (string) names it as the script does. The
`hint` also stands ahead of the figures ([`read_first`](@ref report_read_first)).

`quantity_step_missing` appears once when a Pine strategy's default size after
overrides is a percent of equity or a cash amount and the run has no quantity
step. `args.default_qty_type` is `"percent_of_equity"` or `"cash"`. Without a
step the engine cuts sizes down to six significant digits, so trade quantities
can differ from a chart. Set `mincontract` in the container's `--syminfo` JSON
file or set `qty_step` in C++ or C. Use `1` for whole units.

`symbol_facts_by_default` appears once when a historical or live Pine run
uses defaults for the chart symbol. `args.facts` is an object with only the
missing facts and the values used for them: `session` (`"24x7"`), `timezone`
(`"UTC"`), `mintick` (`0.01`), `pointvalue` (`1`) and `currency` (`"USD"`).
`args.hint` says how to give them.
An explicit value counts even if it equals the default. A `pricescale` and `minmove`
pair also supplies the price step. A `variable_tick_size` table doesn't: a script has one
step at every price, as on TradingView, where `syminfo.mintick` is today's.

`price_step_not_given` appears once when nobody named the price step of the chart's symbol, so that
the script counts in steps of 0.01, and when one of two things makes that matter:

- The script gives a distance in steps: `loss=`, `profit=`, `trail_points=` or `trail_offset=` in
  `strategy.exit`, or `slippage` in `strategy()`. For a future in whole points `loss=50` is then half
  a point and not fifty.
- The open, high, low and close of the last 250 chart bars don't fit 0.01. Either more than a third of
  these prices lie between two steps, so that fills are rounded, or all of them, 100 at least, are
  multiples of a coarser step, 0.05 or more.

`args.hint` (string) says it in the words of the script, for example "`loss=50` is 0.5 here", and names
the step that the prices show. That is what the file shows and no more: take the step from your own market.
Once it is named, also as 0.01, the warning goes away. `args.found` is an object. `price_step` (number)
is that 0.01. `multiple_of` (number) is the coarsest step on which all those prices lie, among 1, 2, 2.5
and 5 of a decimal and 1/8, 1/32, 1/64 and 1/128. It is there only if the warning says something of the
prices and if they lie on one: those adjusted for splits or dividends mostly don't. `price` (number) and
`time_ms` (integer) are the first price between two steps and the open time of its bar in Unix milliseconds,
if more than a third lie there. A price is on a step if it is less than a millionth of itself away, because
a file can hold four-byte numbers.

`price_step_too_coarse` appears once when the symbol's file or a market profile names the step and more than
two thirds of the same prices lie between two of its steps. With the 0.01 of a coin of a hundred dollars
every fill of one of 0.02 dollars is at 0.02. `args` holds the same two, with the step that was named as
`price_step`. A step twice as coarse as the market's isn't noticed, because half of the prices lie on it. Nor is
one that is too fine. Where the last bars are adjusted for splits or dividends, the warning is there although the
step is right. A native program sets its own step and has neither of the two.

`account_currency_rate_missing` appears once, at the start of a historical or live run,
when the script names an account currency, the chart's symbol has another one and the run
has no rate between the two. The account counts 1 to 1 then, so sizes in percent of equity
or in cash, profits and the equity can differ from TradingView's. Give the rates of the pair
([An account in another currency](@ref configuration)), or a rate of 1 if 1 to 1 is what you
want. Rates that begin behind the first bar are rates, too, and give no warning. `args` holds
`account_currency` and `symbol_currency` (strings, such as `EUR` and `USD`) and `hint`
(string), what to do, also where nobody named the symbol's currency. `pineforge-live` refuses
such a run at its start instead.

`request_ended_next_day` says that on some days the chart's bars stopped before the
end of a requested bar, so that its value came with the first bar of the next day. A
run reports it once for each request. `args` holds `days` (integer), how many days
that were; `first_day` (string, `yyyy-mm-dd`), the first of them; `requested_tf`
(string) and `sec_id` (integer). If these are short trading days, list them in
`session_corrections`, and the value comes on the day itself. A week or a month can
also wait because its last days have no bars: list days off in `session_holidays`.
A bar of another symbol ends at the close that was given with it, so a short day
needs its real close there. A live run goes on counting. The hours `24x7` never
give this warning, nor does a request with lookahead on. A native program gets it for
its declared series, too, where these lie on the grid of a chart
(`series_on_chart_grid`) and wait for their close.

`weekday_without_bars_counted` appears once when a run over history counts several days,
for a request, a chart or a call with a timeframe such as `8D`, and no bar came on a
weekday that the hours name. That day counts all the same where the hours end the days:
with a list of days off, on the types `forex`, `cfd` and `crypto`, and in hours without a
close between two days, such as `1700-1700`. A date with hours of its own always counts.
If the market was closed, name all days off in `session_holidays`, also those of the same year ahead of
your first bar, such as 1 January, and each early close with its hours in `session_corrections`: a week
or a month that ends with one has its `time_close` at the usual close otherwise. Or take a market profile
that has them ([The facts of a market](@ref market_facts)). The warning names the first date alone, and with this one named it is
gone while every other weekday off still counts. A price can come too early
without the name: on hours over midnight, on a chart of weeks made from daily bars beside the
exchange's own weekly bars, a request for `W` shows the close of the next week where an
unnamed day off ends a week. `args` holds `days`
(integer), how many days that were; `first_day` (string, `yyyy-mm-dd`), the first of
them; `requested_tf` (string), the timeframe that met it first; and `hint` (string).
A bar of several days, a week or a month doesn't show on which of its days none came. So on
such bars alone the run names no date, and beside a feed of days or shorter bars it does.
It also appears where a daily bar beside a chart of weeks or months can be that of a day off
or of the day behind it, on hours with a night in front of the day (@ref timeframes), and where
the run makes a chart's or a requested week or month from such bars, also on hours that trade
the night through, such as `1700-1600`, and the two dates lie in different ones. On the same hours
it appears where a chart is run from weeks or months, and a request without lookahead for the
exchange's days can show the price of the next chart bar's first day at the end of the one before.
The run says nothing if that one closes with this very day, which is its own then. In all these
cases `days` counts these bars, `first_day` is the last date that the first of them can have, and
`requested_tf` is that timeframe, or the chart's.
And it appears where the run joins a chart of weeks or months from shorter bars, was told no
day off, and such a chart bar, but for the first one, begins with a weekday on which no bar
came. The chart bar opens on that day all the same, so a trade at its opening has that date. No
price is off. `days` counts these chart bars, `first_day` is the first such
weekday, and `requested_tf` is the chart's timeframe. A requested week or month opens there,
too, which only its `time` shows, and the run doesn't warn of it.

`untold_days_without_bars` appears once when no bar came by day on a date that the hours name, nobody
has said that it was a day off, and something that the script asks for can be wrong for want of it.
Over history that is seldom so. The later bars show that the market was closed, so a day, a week, a
month and a bar of several days hold the right bars and end in time. Three things hang on such a date
all the same:

- The evening in front of it has trades, on hours with a night apart from the day, such as
  `1500-0500,0845-1345`. They count for this date and not for the next trading day. So a requested
  day, `2D`, `time_tradingday` and `ta.vwap` are wrong there, and a week or a month that ends with it.
- On any other hours `time()` and `time_close()` of a week or a month that begins with the date count
  from it, and not from the first day with trades. So they do on hours of several entries if one of
  them has no such night.
- It lies right in front of the first bar. Take data from 2 January on, on hours by day alone. Nobody
  has said that 1 January was a day off, so the first month and the first year count as begun before
  the data: a request for `M` stays `na` to the end of February and one for `12M` to the end of the
  next year, and `2D` puts other days together all year. With 1 January named all of them are right.
  The run looks as far back as a period begins that the script asks for. Where more than three such
  dates are missing the data begin in the middle of a month, and it says nothing. Nor does it where a
  script asks for nothing longer than a week and the data begin in the middle of one, unless 1 January
  is among the dates that are missing there.
  A request can also show the first week, month or year although its first trading day isn't in your
  data. That happens on hours that open on the evening before, such as `1800-1700`, and on daily bars
  stamped at a midnight east of Greenwich: from 3 January on, January has no 2 January. The run names
  this date, but not New Year's Day. If the market was open then, let the data begin some days earlier.

A live run has no later bar yet that shows a day off, so a week, a month or a bar of several days can
be wrong around the next one. If the script asks for any of these, the run names all such dates of its
history, since they tell that the market has days off. If the history has none, it names the first one
that comes live, with the first bar or trade behind it.

Take a market profile that has the days off of your market ([The facts of a market](@ref market_facts)), or
name them in `session_holidays`, all of them: beside a named one every other weekday counts as
a trading day. That includes those of the same year ahead of your first bar, such as 1 January: with them the
first week, the first month and a count of several days begin, and no bar shows them. It includes
a holiday on which the market traded by day, too, if the exchange counts it for
its next trading day, as in Osaka. And name the days that closed early with their hours in
`session_corrections`, for a named day also ends the look for early closes in the bars (@ref live_surface).
For a live run name those that are still to come as well. If the market was open and nothing traded, give
the date its usual hours in `session_corrections`.

On the types `forex` and `cfd` each date of the hours counts, with a bar or without, as on TradingView.
So nothing is wrong around one there, and nobody has to name it. The warning comes only for a date in
front of the first bar, where a request doesn't show the first week, month or year or shows it without
this date. The way out is to let the data begin some days earlier.

The warning never comes with the hours `24x7`, nor where the chart's own bars last longer than a day.
Those of several days have a warning of their own, `days_off_not_named`.
Daily bars show themselves which dates have traded, from the first of them on, so beside them a run
over history names only dates in front of the first one. The warning leaves out each date in
one of the two lists above, in the list of all trading days, between the first and the last of the
exchange's own daily bars beside a shorter chart, and among those that the days off of the market
profile cover, from the first year in its list on. A day that ended early has bars and isn't meant.
`args` holds `days` (integer), how many dates the run names; `first_day` (string, `yyyy-mm-dd`), the
first of them; and `hint` (string), what hangs on them and what to do. Where the run tells of such
days with `weekday_without_bars_counted`, this one doesn't come.

`days_missing_in_daily_file` appears once when your bars, shorter than a day, trade on dates for which
the exchange's own daily file has no bar (@ref mtf). Nothing shows for certain what they were: days off
whose trading counts for the next trading day, or trading days whose rows the file has lost. The run
counts them as trading days, as it does without the file. If one of them was a day off, name all days
off yourself, that one with them and those of the same year ahead of your first bar, such as
1 January, too. Many exchanges stamp the bar of the next trading day where the day off opens. If the
bar in front of such a date can be its own, the day off was the date on which this bar opens, and the
warning names both: `2030-01-04 or 2030-01-07`. `args` holds `dates` (string), the first five, each as
`yyyy-mm-dd`; `days` (integer), how many bars the file has too few; `hint` (string); and
`dates_in_doubt` (array of integers), all of these dates, both of a pair, each as `yyyymmdd`. It
doesn't come where you have named a day off, given an empty list or handed in the list of all trading
days, nor for the types `forex`, `cfd` and `crypto`.

`days_off_not_named` appears once when the chart comes in with bars of several days each, such as `2D`
or `3D`, the script requests a day or longer, and nobody has named the market's days off. Such bars
don't show on which dates nobody traded. The run counts the days of each year by the hours to know
where a bar ends, and a day off that nobody has named counts there, too. It shifts that count for every
bar behind it, up to the end of its year, so many of them seem to end a day too early. A requested day
comes a bar late there, and a week or a month can come a bar late or before it is over. With all days
off named these values are right. No bar tells the run whether there is one, so it warns on each such
chart, at its start or with the first such request. A chart of weeks or months doesn't need it: its
bars end with the calendar.

Name all days off in `session_holidays`, also those of the same year ahead of your first bar, such as
1 January, or take a market profile that has them ([The facts of a market](@ref market_facts)). The
warning is gone then, as with the list of all trading days, and so it is with an empty list of days
off, which says that your market has none. With a profile it comes only if the days off of that
profile don't reach from the first bar to the last. On the types `forex` and `cfd` each date of the
hours counts, as on TradingView. So there it comes only if the bars themselves pass over one: behind it
they open out of step with the dates of the hours. With the hours `24x7` it never comes. Where a second
feed shows such a day and the run names it with `weekday_without_bars_counted`, this one doesn't come.
`args` holds `hint` (string), what to do, and `timeframe` (string), that of the chart's bars.

`holidays_counted_as_days` appears once when the run can have more days than the exchange. Many
markets whose day opens on the evening before, such as `1700-1600`, also trade on holidays, mostly for
some hours and some of them up to the usual close. The exchange counts these bars for its next trading
day, and TradingView shows them there. The bars themselves don't tell it. So a run that nobody has
told of the holiday has a day of its own: one bar more on a chart of days that it joins from shorter
bars, a requested day that ends too early, and other days in `2D`. Every average over days counts it.

The run looks through its history when the script first asks for a day or longer, or when it joins
such a chart. A date looks like a holiday if its last bar ends at least an hour ahead of the usual
close. A trading day that closed early looks the same, and only the exchange's calendar tells one from
the other.

If there is a market profile with the days off of your market, take it ([The facts of a
market](@ref market_facts)). Else name every holiday of the exchange up to the last bar in
`session_holidays`, also those that traded for their whole hours, for the run can't see these, and those of the
same year ahead of the first bar, such as 1 January, and each
early close with its hours in `session_corrections`. Then the run has the days of the exchange and says
nothing more. A holiday that traded for its whole hours gives another warning once it is named,
`whole_session_on_day_off`: leave it on the list.

The warning leaves out each date in one of these two lists, those that the days off of the market
profile cover, from the first year in its list on, and those up to the last one of the exchange's own
daily bars. Days off that are named for a part of the data only don't silence it: in a year of which the
list names none, a date without any bar counts, too. It never comes with the list of all trading days, on
bars of a day or longer, on hours by day alone or with a night apart from the day, with `24x7`, or on the
types `forex` and `cfd`, where TradingView has a day for each date. Nor does it where more than a tenth of
all dates and three more stop early, or more than half of them, as in a market with few trades. A live run
looks at its history alone.
`args` holds `days` (integer), how many dates look like a holiday; `first_day` (string, `yyyy-mm-dd`),
the first of them; and `hint` (string), what to do.

`whole_session_on_day_off` appears once when `session_holidays` names a date on which the run's
own bars, shorter than a day, fill every slot of the usual hours up to the close, and the script
requests a day or longer, or makes requests while it runs. Such bars count for the next trading
day: with lookahead a request shows that day's price on them. That is right where an exchange holds
a holiday's session for the next trading day, as futures markets do. Leave the date on the list
there. If it counts the date as a trading day of its own, take it off the list: then its own daily
bars, each a whole trading day, have one for the date. The wrong choice can make requests show prices
too early. If one still comes too early with the date off the list, hand in whole trading days
stamped at their openings.
A date with hours of its own in `session_corrections` doesn't give it, nor does a
session that ends early or lacks a bar, as on many holidays, nor a run with the list of all trading
days. On daily bars it appears when such a date has a bar of its own and a week or a month ends with
it, if the script looks ahead into weeks or months, or makes requests while it runs. That bar counts
for the next week or month then, and a request shows its price there. If the script asks for several
days, such as `2D`, or runs on a chart of them, each bar of its own for such a date gives it: the market
traded, and the count of days leaves that bar out. If the exchange counts it, each bar of several days
is off by one day from there to the end of the year: give the date its hours in `session_corrections`
then, or take it off the list if it had the usual ones. A file that is cut at midnights inside the
sessions has a bar for each date, so there the run says nothing. `args` holds `days` (integer),
how many such dates there are; `first_day` (string, `yyyy-mm-dd`), the earliest of them; `hint`
(string); and `session` (string), the hours of the run.

`filled_rows_on_days_off` appears once when `pineforge-run` or `docker/run_json.py` reads the exchange's
own daily bars of the chart (`own_feeds`), and the same two days of the week only repeat the bar in front of
them: they have its four prices, or all four are its close. It takes three of four weeks of the file. If
nobody has told the hours, it takes four weeks at least, more than half of the other days have to be new,
and a row with a volume of its own is a day like the others. If they are told, a row without a volume that
is stamped with its date doesn't count, because the run leaves it out by itself. A program that fills a file
up for every day of the calendar leaves such rows, as `ffill()` in pandas does. The run takes them for
trading days, so an average of twenty days has them in it, and a request for a day, a week or a month can
show one a bar too early or too late. If the market was closed then, leave them out. An exchange that is
open every day writes the same for days on which nobody has traded: say `session`: `"24x7"` in its facts
then, the values stay, and nothing is said. `args` holds `count` (integer), how many rows of the file only
repeat the one in front of them; `first_day` (string, `yyyy-mm-dd`), the date of the first one; `hint`
(string), what to do; and `timeframe` (string), that of the file.

`file_refused_before` appears once for each file of the exchange's own bars of the chart (`own_feeds`)
that version 2.0.2 refused and that `pineforge-run` and `docker/run_json.py` read now: one of its bars
closes behind the opening of the next one. Without a column `time_close` a bar counts as long as its
timeframe. So a week behind a day off, a month that begins on its first trading day, and a day that
opens in the morning behind one that opened in the evening give the warning, too, although they are
right. But a file whose bars are cut or dated by another clock than the market's, or stamped where they
end, looks the same, and a request can show one of these a bar too early or too late. Compare a few bars
with the chart, and stamp each one at its opening, a week or a month at that of its first trading day. If
the bars are right, a column `time_close` with the time at which each of them closes ends the warning, and
no value changes. `args` holds `bar` (integer), the number of the first such bar in the file, from 1 on;
`hint` (string), what to do; `next_ms` (integer, Unix milliseconds), when the next bar opens; `time_ms`
(integer), when this one does; and `timeframe` (string), that of the file. Version 2.0.2 also refused a
file whose `time_close` lets a bar end at its opening or ahead of it. There the warning names the first
such bar, and `args` has no `next_ms`.

`other_symbol_beside_daily_bars` appears once when a run over history requests another symbol
without lookahead, the chart's bars last longer than an hour, also if the run joins them from
shorter ones, and nobody told the run about its days: no `session_holidays`, no
`session_corrections`, no list of all trading days and no date in the hours. Such bars don't
show days on which their market closed early, and on such a day the script saw the other symbol
up to the usual close. Name all days off in `session_holidays`, also those of the same year ahead of the first
bar, such as 1 January, and all short days with their hours in
`session_corrections`: then the bar ends in time (@ref untold_close). `args` holds `hint`
(string), what to do; `session` (string), the hours that the run used; and `symbol` (string),
the first other symbol as the script names it.

It also appears, with another `hint`, if nobody gave the chart's hours. The run takes `24x7` then,
and each bar of a chart of single days goes on to midnight in the run's time zone. So the script sees
the other symbol up to there, hours behind the close of a market that is shut at night. The files
have to show it. The chart leaves out four weekends or more and has nine of ten weekdays. Most of its
days open away from the last close, by more than a tenth of their range, or the shorter bars of which
they are joined stop an hour or more before midnight. And the other symbol trades through such a
midnight: one of its bars ends there and the next one opens there. If its bars are longer than an
hour, they have no gap in the six days before. Charts of several days, such as `2D`, of weeks or of
months never raise it. Give the hours in `session` and the time zone in `timezone`.

`other_symbol_beside_unlisted_day` appears once when a run over history requests another symbol
without lookahead and the chart's bars within the day, or the shorter ones of which they are joined,
show a date that nobody told: one on which they stop an hour or more before the usual close or, on a
chart of weeks or months, a weekday without any. If the market was closed then, the chart bar was over by that
time. But the run goes by the usual hours, so the script may have seen a price of the other
symbol from after the close. `args` holds `days` (integer), on how many dates that can be;
`first_day` (string, `yyyy-mm-dd`), the first of them; `hint` (string); and `symbol` (string),
the first other symbol with such a date. A date counts only if the chart bar has nothing behind
the stop and the other symbol closes a bar between that and the chart bar's usual end. So a
chart of weeks doesn't count a Wednesday that stopped early. Nor does it count a Friday on which
the other symbol's bars show a closed market (@ref untold_close). If the other symbol is asked for
inside a request of the chart's own symbol, the bar of that request counts in the place of the
chart bar: with a requested day around it a chart of one hour can have such a date, too. Where
trades are rare and the day has gaps before the stop, too, nothing can be said. The last date
of the data never counts.

The `hint` of both ends with one more sentence if an order of the script can fill in the same
bar: a trade of such a day may have used a later price. Without lookahead neither comes where you
gave the chart's hours as `24x7`, and `other_symbol_beside_unlisted_day` doesn't come with the hours
by default, either. Where both symbols have the same hours in the same time zone and you gave them,
`other_symbol_beside_daily_bars` doesn't come.

With lookahead `other_symbol_beside_unlisted_day` speaks of the other symbol's own days. It appears
when the script requests them, a date of that symbol's hours has no trades in its file, nobody told
the run of a day off, and a chart bar opens where the day behind that date could show too early or
too late (@ref untold_close). `days` counts such dates then, `first_day` is the first of them, and
`hint` asks for the days off of that symbol. It comes, too, for a week, a month or several days of that
symbol that begin with such dates, if its days are on file beside them and they stand inside a request
that looks ahead as well (@ref mtf): the script sees them ahead of their first trade. On hours with a
night apart from the day it comes for those that are stamped with their first date alone, too, if the bar
in front ends ahead of such a date: the night behind that one may not have traded. `days` counts the
dates at the first such bar then.

`bars_stamped_at_their_end` appears once when a run over history requests another symbol, with or
without lookahead, and its bars of minutes or hours carry the time of their end: none opens
where the day's hours open, on nine of ten dates one stands at the close itself, and on more
than half of the dates the first one stands at most one bar's length behind the opening. With
hours such as `1700-1700`, which leave no close between two days, the whole week counts as one
day here. Every bar saw the other symbol one bar ahead then, and the results can't be trusted.
Give each bar the time of its opening (@ref stamped_ends). `args` holds `first_time` (string,
`hh:mm`), the time of a day's first bar; `minutes_late` (integer), how far behind the opening
that is; `session` (string), the hours that the run used; and `hint` (string). It comes in the
place of `bars_outside_named_hours`. On hours without a close the stamps never show it.

It also appears without another symbol, and on any hours, where the prices of an auxiliary feed
(#strategy_set_aux_security_feed) show it: each of the run's bars, shorter than a day, closes with
the finer bar that ends at its stamp, and not with a later one. The run takes a stamp for the
opening, so its times are a bar late, and its requests show prices from behind its close. `args`
then holds `hint` and `session` alone. A run that sees it both ways gives the first form.

`bars_stamped_on_another_date` appears once in a historical or live run when the script asks for the
weekday, the date or the clock of a chart bar (`dayofweek`, `dayofmonth`, `weekofyear`, `month`,
`year`, `hour`, `minute` or `second`), the bars were handed in as days, weeks or months, and by the
exchange's clock more than half of them are stamped on another date than the one on which they open.
A file with dates at midnight in UTC is such a file for a share in New York: that midnight is 19:00
or 20:00 of the evening before there. `dayofweek` is the day before then, and a rule for Mondays
works on the bars of Tuesdays. Stamp each bar at its opening. `dayofweek(time_tradingday, 'UTC')`
doesn't take the place of that. It asks for the trading day, and where a night belongs to the day
behind it, that isn't the date on which the bar opens. On bars stamped at their closes it can be a
day later still. Asked so, it doesn't give the warning. `time` is the stamp, too, but by itself it
gives no warning. `args` holds `first_day`
(string, `yyyy-mm-dd`), the trading day of the first such bar, and `hint` (string), what to do. A
chart that the run joins from shorter bars doesn't give it, because the run stamps those bars itself,
nor do the hours `24x7`.

`bars_carry_dates_alone` appears once in a historical or live run when a file of the exchange's weeks or
months (#strategy_set_native_security_feed) carries dates and no times, each stamp a midnight of the
exchange or of UTC, and by the prices of the chart's bars most of its bars hold another week or month than
the one that begins at their date, such as in a file that dates a week by its Friday or by the Sunday
behind it. It also appears where most dates aren't first days and the prices don't tell it, as with too
few of the bars beside the chart. The run reads each date as the first day of its week or month all the
same, so a request shows the bars about a week or a month late, or too early. `args` holds `bar` (string,
`yyyy-mm-dd`), the date that the first such bar carries; `trading_day` (string, `yyyy-mm-dd`), the day
with which it begins in the run; `opens` (string, `yyyy-mm-dd hh:mm`), where that day opens by the
exchange's clock; `hint` (string), what to do; and `timeframe` (string), that of the file. A second such
file has its word at the site of the first request for its bars.

`days_cut_elsewhere` appears once when a request for days, weeks or months reads the exchange's own
bars (#strategy_set_native_security_feed), the midnight of another place cuts them, inside a
trading date of the market, or only their dates are written by that place's clock, and the run
can't read them so. Where the prices of its own bars show the cut, each bar lasts from its stamp to
the next one, and nothing warns. Any other bar goes by the hours of the run's own market, so the
script could see a price up to a day, a week or a month too early, and the results can't be
trusted. The code appears, too, where most of the bars open at the first price of another trading
day than the one for which the run counts them, or of the same day ahead of their stamp, and the
run can't read them by their dates. Then a price can come too early or too late, and `hint` names
the first such stamp, its opening and the hours between them. So it can with weeks or months that
were put together by the dates on which their days open, and not by the trading dates: the code
appears there, too, and `hint` says so. It also appears where no price and no
volume shows which hours such a bar holds, as in a file from another source on a market that hardly
moves. The results may be right then: `hint` says how the run reads the file, and if that is right,
so are they. Leave the file out, or cut it where
the hours open (@ref days_cut_elsewhere). `args` holds `cut_at` (string, such as `16:00 UTC`), the
time of such a stamp; `hint` (string), what to do; `session` (string), the hours that the run used;
and `timeframe` (string), that of the file.

The same code appears where the run's own days are cut inside the trading hours, and the prices show
that the exchange's own week or month ends inside such a day: without lookahead a request has its
last price on the chart bar before. Hand in days, weeks and months that begin where the hours open.
And it appears where a file of months carries dates and no times, and by these the run takes two months
or more from the last trading day of a calendar month on, as where each bears the date of its last day
or of the evening on which it opens. No month begins there, so a price can come too early or too late.

`other_symbol_stamped_late` appears once when a run over history requests days, weeks or months of
another symbol with lookahead, the stamps of these bars lie inside its trading day, behind the
opening, and a chart bar between the two showed the bar before. The midnight of the exchange, of
UTC or of any other place can lie there, as with the hours `1800-1700`, also in a pause behind the
night, as with `1500-0500,0845-1345`. A bar shows only from such a stamp on, because a file can also
cut its bars there (@ref mtf). A day that is cut in the pause opens behind it. So where no close
tells whether it is, the warning also comes if a chart bar in that pause shows the day. It says
nothing where the file shows that it is cut: then it has a bar
for a Sunday's evening or another piece of a session alone, or the bar in front ends with the night
ahead of that pause. Nor does it where the stamps are midnights of the exchange or of UTC and that
symbol's days come with their closes, each ahead of the next opening: then each of them shows from
its opening on, and so does each week or month that begins with one. If the bars are whole trading
days, weeks or months, stamp each at its opening.
If they are cut there, hand in that symbol's days with the close of each (`time_close`). `args` holds
`hint` (string), what to do; `minutes_late` (integer), how far the first such bar is stamped behind
its opening; `opens` and `stamp` (strings, `yyyy-mm-dd hh:mm`), these two times in the time zone of
that symbol; `session` (string), its hours; `symbol` (string), as the script names it; and
`timeframe` (string), that of its bars. Hours round the clock never give it.

`other_symbol_stamped_early` appears once when a run requests days, weeks or months of another symbol
with lookahead, one of these bars is stamped while the market of that symbol is shut, such as at
17:00 beside the hours `1800-1700`, and a chart bar within the day opens between the stamp and the
next opening. A chart bar of a day or longer counts only if it is over by then, and so does the bar of
a request around this one, unless that request looks ahead, too. A stamp at which the hours close is the
bar's own (@ref mtf), so the script sees the bar
from there on, ahead of that opening. Stamp each bar at its opening to see it only from there on.
`args` holds `hint` (string), what to do; `minutes_early` (integer), how far the first such bar is
stamped ahead of the next opening; and `opens`, `stamp`, `session`, `symbol` and `timeframe` as above.
A bar that has ended by that opening doesn't give it, nor does a stamp that carries only a date.

When a run has ended well, `pineforge-run` and `docker/run_json.py` also write those warnings to
the screen (stderr) that tell of a wrong or untold day: `weekday_without_bars_counted`,
`bars_outside_named_hours`, `bars_stamped_at_their_end`, `bars_stamped_on_another_date`,
`chart_bars_stamped_ahead`, `closing_print_before_day_off`, `dates_named_by_day_session`,
`days_cut_elsewhere`, `days_missing_in_daily_file`, `days_off_not_named`, `days_stamped_at_a_close`,
`days_without_last_bar`, `exchange_bars_stamped_at_a_close`, `file_refused_before`,
`filled_rows_on_days_off`, `holidays_counted_as_days`,
`listed_days_begin_late`, `listed_days_end_early`, `bars_on_unlisted_day`, `bars_on_unnamed_day`,
`no_bars_outside_regular_hours`, `other_symbol_beside_daily_bars`,
`other_symbol_beside_unlisted_day`, `other_symbol_stamped_early`, `other_symbol_stamped_late`,
`session_cut_at_midnight`, `untold_days_without_bars` and `whole_session_on_day_off`.
`session_cut_at_midnight` stands ahead of all others there.
The two about a C++ program's closes without a number, `closes_count_as_one` and
`entry_served_by_earlier_close`, stand there, too, and so do
`account_currency_rate_missing`, `entries_not_paid_for`, `price_step_not_given` and
`price_step_too_coarse`. Each warning is one line with the code, the
`hint` and the other `args`, such as `(session: 0930-1600)`. The reports of `pineforge-live`
have no such list. It says every warning on the screen, once, as soon as the run has it. Its ledger
keeps them all, and `pineforge-live status --ledger L` shows them as `warnings`: each once, with its
newest counts and without the lists that some `args` hold.

`bars_outside_named_hours` appears once when an intraday chart, or a chart of days,
weeks or months joined from shorter bars, has bars that open outside every window
of the run's `session` on a trading day. `args` holds `hint` (string), what to do, and
`session` (string), the hours that the run used. With `0930-1600`,
`time("D")` and `timeframe.change("D")` begin the day at the first bar
inside those hours. A chart with bars from 04:00 to 20:00 sets the run's
`session` to `0400-2000` and `session_kind` to `extended`: the day then
begins with the first early bar, and early and late bars count in a
requested day, week or month if the run has no `regular_hours`. Setting
`extended_hours` alone does not move the start of the day. A single date that opens
earlier or ends later than the others goes into `session_corrections` with its hours.
A chart of days, weeks or months that the run joins from shorter bars leaves these
bars out. It goes by the clock on every date, so a Saturday beside `1700-1630:23456`
keeps its bars inside the hours, and a date that trades behind them alone keeps those.
With such a chart `args` also holds `bars` (integer), how many bars of the history it left
out, and `hint` says how to count them. If they are those of a closing auction some minutes
behind the close, write the hours with an ending that holds them, such as
`1300-1600E1300-1611` for the afternoon in Hong Kong (@ref mtf): then each belongs to the last
bar in front of that close. On hours with a night apart from the day, such
as `1500-0500,0845-1345`, such a chart keeps every bar and does not warn.

`no_bars_outside_regular_hours` appears once when `session_kind` is `extended` and the run's bars,
shorter than a day, trade on twenty days or more without one that opens outside the regular hours.
The file then holds the regular hours alone, or its early and late bars are missing. On a chart with
early and late trading `session.islastbar` waits for the last late bar, so it is true on no regular
one, and every day begins and ends with the hours in `session`. If the file holds the regular hours
alone, set `session_kind` to `regular`, give `session` these hours and each short day in
`session_corrections` its regular ones, such as `0930-1300` in place of `0400-1700`: else a short day has no
last bar, and its value comes with the next day. Or take a market profile that is for the regular hours
alone, such as `us-shares` ([The facts of a market](@ref market_facts)). The regular hours are those of
a share in New York (`0930-1600`, where `session` holds these or `0400-2000`), for any other symbol
the `regular_hours` of its facts; without them it does not appear. A print at the close counts as no
late bar. A live run looks through its warmup. `args` holds `days` (integer), on how many days the
bars trade, `hint` (string), what to do, `regular_hours` (string) and `session` (string).

`days_stamped_at_a_close` appears once when the run's own daily, weekly or monthly bars are
stamped at the session's close, such as a share's daily bars at 16:00 beside `0930-1600`. Each can
be the one that ends there or the one that opens next, as a Monday's at Friday's close (@ref mtf).
The run counts it as the one that ends there. If your file stamps each at the close before it instead,
stamp them at their openings. Beside `1500-0500,0845-1345` that is 15:00 on Friday for a Monday, where
its night opens, and not Friday's 13:45. Or hand in the chart's shorter bars as an auxiliary feed, too
(#strategy_set_aux_security_feed): their prices show which of the two it is, and the run is silent.
Else a week or a month begins a bar late and ends with the first bar of the next one. `args` holds
`hint` (string), what to do, and `session` (string), the hours that the run used. Bars stamped at
midnight tell a date and don't raise it. Nor do those at 17:00
beside `1800-1700`, which count for the day that opens at 18:00, unless one of them is stamped there
on Friday, when nothing opens. A few such days with neither a Friday's stamp nor a Sunday's do raise
it, since nothing in them tells the two apart: the run reads each as the one that opens next, but the
values of another symbol go by the close and can be a day old. Where a night comes ahead of the day,
daily bars between a close and that evening raise it as well, such as 14:00 beside
`1500-0500,0845-1345`: each can have ended by then or open with the evening. The list of all trading
days can tell the two apart (@ref mtf), and so can the prices. If neither does, the run counts each as
the one that has ended. It also appears for the days of an
auxiliary feed with such stamps
beside a chart of weeks or months. A week opens with its first day, so the chart's opening prices
mostly tell which of the two each day is. If no chart bar opens at the price of the first day in it,
the run reads each day as the one that ends at its stamp, and a week can show the first price of the
next one. `args` holds `timeframe` (string), that of the feed, as well then. And it appears when
the run joins its chart from bars of several days, such as `2D`, that are stamped at their ends, also
round the clock: a requested week or month can come a bar early there. Stamp these bars at their
openings.

`exchange_bars_stamped_at_a_close` appears once when the exchange's own daily, weekly or monthly
bars (#strategy_set_native_security_feed) are stamped where a session closes, beside a run of
bars whose prices don't tell whether they end there. Beside shorter ones fewer than five of them
have such bars at both places then, or no other bar has their closes nor their opening prices; of
five weeks or months or fewer one is enough. Beside days, weeks or months it comes for weeks and
months alone, where the highs and the lows can tell it, too: both readings of the stamps hold them
then. The run reads
each as the bar that opens next (@ref mtf). If they end there, stamp them at their opening. It comes,
too, where the highs and the lows of weeks or months say one thing and the places of their openings and
closes another, as in a file without the dividends. If the run reads each as the one that ends at its
stamp then, and it opens there, the script could see prices up to its whole length too early. `args`
holds `hint` (string), what became of them and what to do; `session` (string), the hours that the
run used; and `timeframe` (string), that of the first such bars.

`chart_bars_stamped_ahead` appears once when a chart is run from weekly or monthly bars that are
stamped in the pause ahead of their session, such as 17:00 on a Sunday beside `1800-1700`, and a
request for days with lookahead reads the exchange's own (#strategy_set_native_security_feed), which
are stamped at their opening. It goes by the chart bar's stamp, so it can show the day before the
week or the month (@ref mtf). Stamp both files the same way. It appears, too, beside any request that
reads the exchange's own bars, with lookahead or without it, where the chart's weeks or months carry
dates and no times and the run takes two or more of them for the week or the month behind their date,
as where each month bears its last date and that is a Sunday. A request can show prices of that later
month then. A week counts only if it closes with the exchange's day in front of its date, for it can
bear the Sunday ahead of it as well. Date each bar by its first day. `args` holds `hint` (string), the
same in short; `session` (string), the hours that the run used; and `timeframe` (string), the chart's.

`bars_on_unnamed_day` appears once when a chart bar opens inside the hours of the run's
`session` on a date that these don't name, such as a Saturday beside `0930-1600:23456`,
and the script requests a day or several days. The date counts as a trading day all the
same, or for the next one where a night stands apart from the day, as in
`1500-0500,0845-1345:23456`. Where the list of all trading days leaves it out, too, its bars
are in no day of a chart within the day (@ref mtf). Beside such a night it also appears if the data
end on that date and a request with lookahead for weeks or months can show their last prices too
early, because no bar tells yet for which week or month they count. On a chart of days that the run
joins from shorter bars, with hours over midnight, such a date can also lie behind a day of
`session_holidays` that trades. Both are in one bar with the next trading day then, and the date
counts for that day.
A live run says it with the first bar or trade on such a date, whether or not the hours name days, if
the script asks for a day or longer, `W` and `M` included. It learns of the date only then, and a
week, a month or a bar of several days can have ended with the day before. Name the next one with its
hours before it comes: `hint` has the line that would have named this one, with the usual hours, such as
`session_corrections=20350120=0915-1530`.
Name such a date beside all days off and all days that close early. With one date named alone every other
weekday counts as a trading day, and no bar shows an early close any more. A market profile has these days,
and your entries in `session_corrections` join its own ([The facts of a market](@ref market_facts)).
`args` holds `first_day` (string, `yyyy-mm-dd`), the first such date;
`hint` (string), what became of it and what to do; and `session` (string), the hours that
the run used. With the date and its hours in `session_corrections` it does not appear.

`chart_bars_from_usual_opening` appears once when the list of all trading days
(`symbol_calendar_days`) opens a day at another time than the run's `session`, and the run
joins its chart's bars from shorter ones: on that day they count from the usual opening
(@ref timeframes). Where one of them opens at the listed time all the same, such as 10:30 on
a chart of 60 minutes from 09:30 on, nothing differs and it does not appear. `args` holds
`first_day` (string, `yyyy-mm-dd`), the first such day, and `hint` (string), what to do.
With the date and its hours in `session_corrections`, too, it does not appear.

`listed_days_begin_late` appears once when the list of all trading days
(`symbol_calendar_days`) begins behind the run's first bar, the run can see it, and the chart or
a request has bars of several days, weeks or months. The run counts the dates ahead of the list
by the usual hours (@ref timeframes). The first week, month or quarter, or another bar of several
days, can come out wrong then, also with a price that is still to come. Begin the list a year
before the first bar, with every trading day and no day off in it. In a list that begins exactly
with the first bar, a week or a month that the data cut off counts as a whole one. For the time
before a market began, name the days on which it would have traded. Days off named in
`session_holidays` don't take the place of that, and the warning appears with them, too.
It can also appear for a list that begins exactly with the data, beside a file that is cut at
another place's midnight, or one of weeks or months that dates its bars by the calendar. It never
appears for one that begins a year before them.
On a chart from a file of weeks or months the list can also begin inside the first bar. The run
sees that by shorter bars beside the file, such as the exchange's days, or by the file's own
stamps. If a later bar of the file is stamped on a day off, or its bars at their closes, and no
shorter bars beside it reach back so far, the run can't see it and says nothing.
`args` holds `first_bar` (string, `yyyy-mm-dd`), the date with which the bars begin, `first_day`
(string, `yyyy-mm-dd`), the first day of the list, and `hint` (string), what to do.

`listed_days_end_early` appears once when the list of all trading days (`symbol_calendar_days`) ends
ahead of the date of the run's last bar, and the script asks for a day or longer or the run joins its
chart's bars of a day or longer from shorter ones. Behind the last listed day the run goes by the
usual hours: a day off counts as a trading day, and a day that closed early lasts to its usual close.
So a day, a week, a month or another bar of several days can come out wrong there. Hand in the list to
the end of the data. A live run says it of its history, or else with the first bar or trade behind the
last listed day. With bars shorter than a day it even stops at the next day off, whose bars it misses.
So give it the days that are still to come, too.
`args` holds `hint` (string), what to do; `last_bar` (string, `yyyy-mm-dd`), the date with which the
bars end, or that of the live bar; and `last_day` (string, `yyyy-mm-dd`), the last day of the list.

`bars_on_unlisted_day` appears once when the list of all trading days (`symbol_calendar_days`)
leaves out a weekday of the hours between two others, the run's bars show that it traded, and the
script requests bars of a day or longer, or the run joins its chart's from shorter ones. The run
takes such a day for a day off (@ref timeframes). A day, a week, a month or another bar of several
days can come out wrong then, also with a price that is still to come. If the market was open that
day, put it on the list. If the exchange counts these prices for its next trading day, as on many
holidays of futures markets, name each such date in `session_corrections` as a day off, such as
`[20350115, "DAYOFF"]`: then they count so here, too. If the
market was shut, a seller has filled in the rows: take them out of the file. Naming the date would put
them into the next day, which would open at their price. With the date named, as a day off or with hours
of its own, the warning does not appear. Beside bars of several days, weeks or
months only the exchange's days
(#strategy_set_native_security_feed) or the shorter bars of an auxiliary feed show such a day.
Without them the run says nothing. Nor does it where bars of days can hold the evening of another
trading day, as with hours over midnight in a file that another place's midnight cuts. `args` holds
`days` (integer), how many such days there are; `first_day` (string, `yyyy-mm-dd`), the first of
them; and `hint` (string), what to do.

`bars_in_no_chart_bar` appears once in a live run when a bar comes for a bar of the chart that has
been calculated already. That is so behind the hours that `session_corrections` gives a date, behind
a day's usual close if `session_corrections` lets the next date open late, and behind the close that
the list of all trading days (`symbol_calendar_days`) gives a date, for a trade, too. And it is so for
a Saturday or a Sunday that trades although the hours name no days:
a week or a month that the run joins from shorter bars is over with its last weekday then. The third
case is a bar behind a close where the hours go on for a while, such as `0845-1345E0845-1346`, if the
feed has sent none there before, in the history or live: the chart's last bar was calculated at that
close. From the next such close on the run waits for it. What
comes so late is in no bar of the chart (@ref streaming). A run over history has it in that bar and
doesn't give this warning. Name a date of a weekend with its hours in `session_corrections` before
its week or month is over. `args` holds `first_day` (string, `yyyy-mm-dd`) and `first_time`
(string, `hh:mm`), the opening of the first such bar or the time of the first such trade by the
clock of the exchange, and `hint` (string), what became of it and what to do. In the third case it
has `first_close` (number or null) as well, the closing price of that bar.

`days_without_last_bar` appears once when the script reads `session.islastbar` and some days have no
bar with the flag: their bars stop ahead of the end of the day, and nobody named the date. What a script
closes with the flag stays open over such a day. On TradingView a day without a bar at its end has no
last bar either, and a thin share can have such days every week. But where TradingView knows that the
exchange closed early, it gives the flag to the last bar of the short day: on US shares from July 2019
on. The run knows that only if you name all short days of that kind with their hours in
`session_corrections`, such as `[20251128, "0930-1300"]` for a share in New York,
and all days off in `session_holidays` (@ref timeframes), or take a market profile that has them
([The facts of a market](@ref market_facts)). Name an older short day only if you want the exchange's own
hours: on TradingView's charts it is a whole day. Beside a market profile `hint` leaves the days off out,
for a list of your own would take their place.

A run over history looks through its days at the end. The last day of the data doesn't count, since it
can still go on, nor does a date that is named. On a chart of the regular hours alone it needs one named
day at least: without any, the last bar of each day has the flag (@ref live_surface). A live run gives
the warning for its history, or else with the first bar behind the first such day. There a day that
stopped early has no last bar in any case, since no later bar had come yet.

`args` holds `first_day` (string, `yyyy-mm-dd`) and `first_time` (string, `hh:mm`), the opening of the
last bar of the first such day by the clock of the exchange, and `hint` (string), what to do. For a
history there are also `days` (integer), how many such days it has, and `of_days` (integer), of how many.

`live_input_at_a_close` appears once in a live run when a trade, or a bar of the chart's own
timeframe, is stamped where trading ends, by the hours and by the dates that the run lists, and
nobody said that the feed sends closing prints: at 16:00 on `0930-1600`, for example, or at noon
ahead of a break. A trade in the minute behind the close counts, too, for that of an auction comes
a moment later. The run takes the bar or the trade like any other one. A run over history reads a
closing print otherwise in its requests, so these, and with them trades, can differ
(@ref streaming). If the feed sends closing prints, say so before the run with
`strategy_set_syminfo_metadata(s, "closing_prints", 1)`, or in `pineforge-live` with
`--syminfo closing_prints=last`. If it sends one in front of each break inside the trading day as
well, such as noon or the end of a night, the value is 2, or `all`. If it stamps each bar at its
end, stamp the bars at their openings. If it goes on behind the close, leave out what comes then or
give the run the longer hours. A chart of a larger timeframe refuses such a bar, and so does
`pineforge-live` on every chart, but not on hours round the clock such as `1700-1700`. There a bar at
Friday's close raises the warning on every chart, also on one that is made of shorter bars. Hours that
go on for a moment behind their close, such as `0845-1345E0845-1346`, don't raise it.

With `closing_prints` at 1 a run gives the same warning only where the trading day goes on behind a
close: at noon ahead of a break, or at the end of a night that opens the day, as Monday's does on a
Friday where the hours put it there. Nothing waits for a print there: a chart bar that the break
cuts short ends with its last input, and a print behind it is in none. The warning names the first
such bar or trade, on every chart. If the feed sends one there each time, set 2, else leave this
one out of the feed. A print at the last close of a day doesn't raise it, nor does one at an early
close that the run was told. With 2 none does. In both cases `args` holds `first_day` (string,
`yyyy-mm-dd`) and `first_time` (string, `hh:mm`), the first such time by the clock of the exchange,
and `hint` (string), what to do.

`closing_print_missing` appears once in a live run that was told with `closing_prints` at which
closes its feed sends a print (@ref streaming). If one doesn't come there, the run names the first
such close, with the next bar or trade, or with a time behind it. What ends at that close comes only
then, one bar late, and the strategy can make other trades than its backtest. If the feed sends none
there, set `closing_prints` to what it sends. If one is missing, hand it in before the next input: one
more bar, stamped at the close, with the last price and volume 0, in the history file as well. While
a live feed is silent, the screen of `pineforge-live` also says by the computer's clock that a print
hasn't come yet. That is no warning of this list, for a closing auction can take ten minutes and
more. A run whose prints all come never has the warning, and it changes no value. `args` holds
`first_day` (string, `yyyy-mm-dd`) and
`first_time` (string, `hh:mm`), that close by the clock of the exchange, and `hint` (string), what to
do.

`closing_print_before_day_off` appears once when a closing print lies in front of a day off of
`session_holidays` that would open at the same moment by the hours, as round the clock: at 17:00 on
a Thursday on `1700-1700` with the Friday off. The print is the last price of that Thursday. But the
run also takes it for the opening of the next trading day, of its week and its month: their times,
such as `time("D")` behind the day off, show Thursday's 17:00 in place of Sunday's. A chart of days,
weeks or months that the run joins from shorter bars can begin a bar with the print. A requested week
or longer can come one chart bar late there, and on a chart of weeks a live run can have more of them
late than its backtest and trade otherwise. Where one weekday opens at another time than the day
before it closes, such as Monday on `1700-1700:3456|1715F-1700:2`, the trading day in front of the
day off lacks the print as well. A run over history names the first such print as it begins: a bar at
that close with no other one on the day off. A live run names the first that comes, if
`closing_prints` is set. Leave all closing prints out, of the feed and of the history file, and don't
set `closing_prints`: then each day opens with its own first bar. Beside the list of all trading days
the warning doesn't come. `args` holds `first_day` (string, `yyyy-mm-dd`) and `first_time` (string,
`hh:mm`), that close by the clock of the exchange, and `hint` (string), what to do.

`live_run_can_part` appears once at the start of a live run, ahead of its first live input, if the
start shows that the run can part from a backtest over the same bars, or have a chart bar later than
the feed. The run goes on all the same. `args` holds `hint` (string), what can differ and what to do,
and an object for each such case, under its name. There are three cases now:

- `hours_go_on_unseen`: the hours go on for a while behind a close, such as `0845-1345E0845-1346`, and
  no bar of the history opens there. If the feed sends one, the first one comes too late for the
  chart bar that has ended at the close, and `bars_in_no_chart_bar` names it then. A feed of single
  trades has no part in it (@ref streaming). The object holds `close` and `until` (strings, `hh:mm`),
  that close and the end of the hours behind it, by the clock of the exchange.
- `several_days_wait_for_the_next_row`: on a chart of several days, weeks or months, such as `2D`, made of
  bars of days, the bar that ends with the first day behind a day off comes only with the next bar of the
  feed, if the feed stamps that day with the evening of the last day that traded. Its order goes out a
  trading day late then, and the trades are those of a backtest. It is so where a night lies apart from the
  day, as in `1500-0500,0845-1345`, and the history shows how the feed stamps a day: a Monday with Friday's
  evening. Behind each bar of the feed tell the run the time a few minutes after the close of its day,
  ahead of its evening, and the bar comes in time (@ref streaming). The object holds `timeframe` (string),
  that of the chart, and `day_off` (string, `yyyy-mm-dd`), the first such day off.
- `day_off_ends_unseen`: the list of all trading days (`symbol_calendar_days`) has a date on which the
  usual hours trade in the day of a later one, as a day off that trades for the next trading day. It
  doesn't say when trading stops ahead of that day's close. Where such a stop cuts a chart bar short, the
  bar can come only with the next bar of the feed. Its order goes out one bar later than the backtest's
  then, and the trades are those of a backtest. It is so on a chart within the day that the run puts
  together from shorter bars. Give the later day hours of its own in `session_corrections`, with those of
  the day off in front, such as `0900F1-1500F1,0800-2350`, and the bar comes in time. The object holds
  `day_off` and `counts_for` (strings, `yyyy-mm-dd`), the first such date and the later one.

A run that goes on with its saved state keeps what its first start has said.

`bars_on_named_day_off` appears once in a live run on bars or trades within the day, when the first
one comes on a date that `session_holidays` names. They count for the next trading day, live and over
history alike. But a run over history knows ahead that the date trades, and a live run took it for
closed until then. So `time_close()` of several days, a week or a month that ends in front of the
date has told a later end live than in a backtest. What it has told can't be taken back. If the date
trades for itself, take it off `session_holidays`. If its hours belong to the next trading day, as an
exchange can hold them, say so in that day's own hours in `session_corrections`, such as
`1700F2-1200F1,1700-1600` for a Tuesday behind a Monday off, or give the list of all trading days
(`symbol_calendar_days`) with the opening of that day: then a live run knows it ahead, too, and the
warning doesn't come. `args` holds
`day_off` (string, `yyyy-mm-dd`), the date; `first_day` (string, `yyyy-mm-dd`) and `first_time`
(string, `hh:mm`), its first bar or trade by the clock of the exchange; and `hint` (string), what to
do.

An absent getter or an empty list leaves the report byte-identical to the earlier
shape, with no `warnings` key. Unknown codes and their argument objects are
preserved; extra element keys are ignored and malformed elements are dropped.
`run_warnings_unavailable` with empty `args` is retained as a warning.
Metrics-only or sink-only shapes that bypass these two report assembly sites
do not carry the key. Warnings are outside provenance, fingerprints, trade CSVs
and sink records. This optional field is a minor report-schema addition;
in 1.14.0 it left the C ABI and stream layout at 5 and did not change the
sink wire or fingerprint versions.

`/diagnostics/converter_warnings` comes from the converter, not from the engine. It has all that
the converter warns of in a script that it does convert, the calls that only draw as well. The
[converter's page on warnings](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/main/docs/warnings.md)
says of each code what it means and what to do. The container writes the list into a file and names
it with `--converter-warnings FILE`. `pineforge-run` and `docker/run_json.py` copy it into the report
as it is. A report without the key doesn't say that the converter was content: a library that was
built ahead of the run (`PINEFORGE_BUILD_ONLY`) and a `strategy.cpp` of your own come without the
list. If the file holds no such list, the report has no key, the screen (stderr) says so, and the run
goes on. Like the engine's warnings, these are outside provenance, fingerprints, trade CSVs and sink
records.

All three cache fields are absent at zero; a cache disabled by policy adds no event.
Older modules without the getter omit all three fields. Admission starts a new
accounting lifetime. These diagnostics add no fields to `pf_report_t` or the
72-byte `pf_report_sink_diagnostics_v1`. The current module uses ABI 10.

`report_sink` is a reference, not an embedded sink header. Its members are
present in exactly this order, matching `REFERENCE_KEYS` in
`tests/test_run_json_sink_summary.py` and the selected pin's assertion:

| Member | JSON type | Presence and meaning |
| --- | --- | --- |
| `path` | string | Present: `PATH` as passed to the writer. |
| `schema` | string | Present: `"pf-report-sink"`. |
| `version` | integer | Present: `1`, giving file contract `pf-report-sink/v1`. |
| `run_id` | string | Present: the caller's `ID`; default `""`. |
| `counts` | object of integer values | Present: enabled tags in `E`, `T`, `O`, `V`, `K`, `X`, `H` order, including zero counts; disabled tags are absent. |
| `sha256` | string | Present: 64 lowercase hex digits over header and data lines including LF, excluding the trailer. |

`E` and `T` are always enabled. `O`, `V`, `K` carry requested outputs;
`X` and `H` carry enabled trace/hash recording. The reference counts and digest
match the complete trailer and engine receipt.

With `--report-sink-format 2` the sink is a [result file](@ref result_file), and
the same members describe that file. `schema` is `"pineforge-result"` and `version`
is `1`. `counts` has the names of the tables in the place of the tags: `equity`,
`trades`, `series`, `events`, `constant`, `trace` and `hashes`. `sha256` is the
check sum of the file's first `end`. It covers all that the engine wrote, but not
the printed report, which stands behind it. Such a report has `report_sink` with
`--report-sink-fd N` too, without `path`; the text form in a descriptor is not named
in the report.

Every member of `summary` is present:

| Member | JSON type | Meaning |
| --- | --- | --- |
| `total_trades` | integer | Closed trades: sink `count_t - open_count`. |
| `wins` | integer | Closed trades with positive PnL. |
| `losses` | integer | Closed trades with negative PnL. |
| `win_rate_pct` | number | Wins divided by trade count times 100, rounded to four decimal places; zero for no trades. |
| `net_pnl` | number | The report's net profit. A converted script's is closed PnL less the entry fees paid on open lots, with what a trade made that closed at a price of exactly 0. `metrics.all.net_profit` leaves that out. |
| `avg_trade` | number | `net_pnl` divided by closed count, so it counts such a trade in full; zero for no closes. |
| `best_trade` | number or null | Maximum PnL of a closed trade; null when no trade has closed. |
| `worst_trade` | number or null | Minimum PnL of a closed trade; null when no trade has closed. |
| `max_drawdown` | number | Nonpositive ordered trade-PnL-prefix drawdown, not equity drawdown. |
| `bars_processed` | integer | Evaluated input bars consumed, including selected-run preroll. |

A native program can report a position that is still open at the end, with
`NativeRunSpec::report_open_position_at_end`. Its totals in `metrics` count that
trade like a closed one, as in 1.16.0, and so does this summary.

In `pf_report_sink_summary_v1`, the two `null` extrema correspond to NaN
when `complete == 1` and `count_t == open_count`. This includes a run with
no orders and one with only open trades. A single trade closed at break-even
gives zero for both fields. Before a successful trailer, `complete` and the
summary values are zero.

Every `metrics` block is present as an object: `all`, `longs`, `shorts` and
`equity`. Each field in the following table is present in **each** of `all`,
`longs` and `shorts`; the type applies to every named field. Non-finite metric
doubles serialize as `null`, preserving the existing undefined-statistic
convention.

| Members in each trade-stat block | JSON type | Presence |
| --- | --- | --- |
| `num_trades`, `num_wins`, `num_losses`, `num_even` | integer | Present. |
| `max_consecutive_wins`, `max_consecutive_losses` | integer | Present. |
| `percent_profitable`, `net_profit`, `net_profit_pct`, `gross_profit`, `gross_profit_pct`, `gross_loss`, `gross_loss_pct`, `profit_factor`, `expectancy` | number or null | Present. |
| `avg_trade`, `avg_trade_pct`, `avg_win`, `avg_win_pct`, `avg_loss`, `avg_loss_pct`, `ratio_avg_win_avg_loss` | number or null | The ratio is null without wins or without a positive average loss. A converted script's is zero with losses but no wins. |
| `largest_win`, `largest_win_pct`, `largest_loss`, `largest_loss_pct`, `commission_paid` | number or null | Present. |
| `avg_bars_in_trade`, `avg_bars_in_wins`, `avg_bars_in_losses` | number or null | Null when the corresponding trade, win or loss count is zero. A converted script shows zero there. |

| Members in `metrics.equity` | JSON type | Presence |
| --- | --- | --- |
| `max_equity_drawdown`, `max_equity_drawdown_pct`, `max_equity_runup`, `max_equity_runup_pct` | number or null | Present. |
| `buy_hold_return`, `buy_hold_return_pct`, `time_in_market_pct`, `open_pl` | number or null | Buy and hold uses the price change from the first open to the last close on the full capital, in account currency and as a percentage of starting capital. A converted script with a fill uses whole size steps bought at the entry of its first listed trade and held to the last close. |
| `sharpe_tv`, `sortino_tv`, `sharpe_bar`, `sortino_bar`, `cagr`, `calmar`, `recovery_factor` | number or null | Present. |

With `--outputs`, its retained members occur in the following order, matching
`OUTPUT_KEYS` in `tests/test_run_json_sink_summary.py`. Their sizes depend on
the script definition, not the number of observed bars/trades/events:

| Member of `outputs` | JSON type | Presence and meaning |
| --- | --- | --- |
| `schema_version` | string | Present: `"pineforge-outputs/v1"`. |
| `message_format` | string | Present: the manifest's format, default `"pineforge/v1"`. |
| `manifest_sha256` | string | Present: SHA-256 of the module's original manifest bytes. |
| `manifest` | object | Present: the parsed output manifest. |
| `constants` | array of numbers or nulls | Present: one value per run-constant index, with existing encodings. |
| `hlines` | array of objects | Present: one horizontal-level entry per declared hline; each has `output` (string) and `price` (number or null). |
| `bars` | object | Absent: row-time history remains in `O` records. |
| `series` | array of objects | Absent: slot-value history remains in `O` records. |
| `events` | array of objects | Absent: event history remains in `V` records. |

Without `--outputs`, the whole `outputs` key is absent. Run constants also
remain in the sink's single `K` record when outputs are enabled.

## Trade fields

| Field | Type | Meaning |
| --- | --- | --- |
| `total_trades` | `int` | Logical row total, including range-end rows. Equals `trades_len` only on the owning-array route; remains T when SUMMARY_ONLY, STREAMED or a legacy sink returns no resident rows. |
| `trades` | `pf_trade_t*` | Owning array in report order: script-driven closed rows, then report-only range-end rows. NULL in SUMMARY_ONLY/STREAMED. |
| `trades_len` | `int` | Resident array length, independent of the logical total. |
| `net_profit` | `double` | Sum of all trade PnL in account currency, range-end rows included. A converted script's is closed PnL less the entry fees paid on open lots, with what a trade made that closed at a price of exactly 0. |

### pf_trade_t

```c
typedef struct pf_trade_s {
    int64_t entry_time;     /* Unix ms */
    int64_t exit_time;      /* Unix ms */
    double  entry_price;    /* incl. slippage */
    double  exit_price;
    double  pnl;            /* net of commission, in account ccy; a converted script's trade
                               that closed at a price of exactly 0 shows 0, in percent too */
    double  pnl_pct;        /* net return-on-cost: pnl / (entry_price*abs(qty)*pointvalue*fx
                               + entry fee) * 100; in ten-digit money from the values at both prices */
    int     is_long;        /* 1 = long, 0 = short */
    double  max_runup;      /* peak favorable whole-trade excursion,
                               account ccy, net of entry fees */
    double  max_drawdown;   /* peak adverse whole-trade excursion,
                               account ccy, net of entry fees */
    double  qty;            /* filled quantity, below zero for a lot that units below zero opened */
    double  commission;     /* ABI v2: entry+exit commission deducted from pnl */
    int32_t entry_bar_index;/* ABI v2: script-bar index of entry fill (0-based) */
    int32_t exit_bar_index; /* ABI v2: script-bar index of exit fill (0-based) */
    int32_t open_at_end;    /* ABI v3: 1 on the range-end close of a position still
                               open after the final bar (TradingView's deep-backtest
                               accounting: exit = last bar at its close, no Signal) */
    double entry_commission; /* ABI 9: paid entry share, also last in sink T */
} pf_trade_t;
```

Each row of the trade list has one number more than in 1.16.0, the fee paid at the entry
(`entry_commission`), so a report of a million trades takes 8 MB more memory.

`max_runup` and `max_drawdown` are the trade's whole-position Maximum
Favorable Excursion (MFE) and Maximum Adverse Excursion (MAE) in account
currency, net of entry fees — already scaled by `qty` and the point value. Beside a bar's high and low they count its open, the price of every fill and the price at which the trade itself opened. By TradingView's list of trades both have the sign of `qty`, so for a quantity below zero they are zero or below, and `pnl_pct` keeps the sign of the profit. A script reads the same numbers. In a Pine run a trade counts what is seen after its own fill: one that opens and ends at the same price before the account has looked again has neither a run-up nor a drawdown, and the fee doesn't count as one (recorded). A trail whose start is 0 or whose `trail_points` are infinite lets its own trade see a price of 0 (recorded).

In JSON reports, each trade's `entry_price`, `exit_price`, `pnl`,
`pnl_pct`, `max_runup`, `max_drawdown` and `commission`, and the summary's
`net_pnl`, `avg_trade`, `best_trade`, `worst_trade` and
`max_drawdown`, and each equity-curve point's `equity` and `open_profit`, are
`null` when the calculated value is too large for a double. The run goes on,
and a sum that meets such a value is `null` as well.
A trade's `qty` is not a calculated value: `pineforge-run` and `run_json.py`
print no trade without it and fail with `report_result_invalid`.

The names and comments of a trade are not in this struct and not in the JSON
report. A C host reads them with `strategy_closed_trade_entry_id`,
`strategy_closed_trade_exit_id`, `strategy_closed_trade_entry_comment` and
`strategy_closed_trade_exit_comment`. `pineforge-run --trade-text PATH` writes
them to a file of their own.

For path and fd report sinks, an `E` record with nonfinite `equity` or
`open_profit` is written with `null` in that column.
The v1 E descriptor keeps the nullable `f64?` for byte
compatibility, and the writer emits `null` for a missing E value; the converter
and finalizer keep a null E in the verified stream.

In ordinary mode without `--run-phase-fd`, a non-finite double elsewhere in the
report document fails with `report_result_invalid`, `field` equal to
`report.document` and `reason` equal to `nonfinite`.

### Numbers as TradingView shows them

The report keeps a trade's numbers as 64-bit floats with all their digits.
TradingView shows fewer. In its trade list the entry and exit price, the profit,
the run-up, the drawdown and the cumulative profit, as amounts and as
percentages, are the nearest 32-bit float in its shortest form. The size, the
value of the position and the commission keep all 64 bits. The largest winning
and the largest losing trade in percent appear in `engine_trades_tv_figures.json`
rounded to 12 decimals, with a tie rounded away from zero. A CSV file
exported from TradingView can round its percentages to two decimals instead.

`scripts/run_strategy.py` writes three lists with the same rows and columns,
then gives the other percentages in two files beside them. A renamed list
uses its own name in place of `engine_trades` in all four companion files.

| File | How it prints numbers |
| --- | --- |
| `engine_trades.csv` | Fixed decimals: six for prices and amounts, four for the percentage, at most eight for the quantity. |
| `engine_trades_full.csv` | All digits of the report's numbers; the percentage has four decimals. |
| `engine_trades_tv_digits.csv` | TradingView's digits: the quantity as a 64-bit float; prices, profits, percentages and excursions as 32-bit floats. |
| `engine_trades_tv_percent.csv` | One row per trade, newest first: `Trade #`, `Favorable excursion %`, `Adverse excursion %`, `Cumulative PnL %`. Each percentage uses the shortest text for the nearest 32-bit float. |
| `engine_trades_tv_figures.json` | The run's `metrics.all` values `largest_win_pct` and `largest_loss_pct` as text with 12 decimal places, or `null` for a missing value. |

The first three lists name two columns `Favorable excursion USD` and
`Adverse excursion USD` for every account. The amounts are in the account's
currency.

Use the third list to compare digit by digit. It writes no exponent, no decimal
point after a whole number, and an empty cell for a missing number. Profits are
added with all their digits and only the printed sum is rounded: profits that
were rounded first can add up to another number.

The two excursions are percentages of what the entry cost in account currency:
price times quantity times point value and the entry fee in one sum, which then
loses the quantity's sign. A trade's return has the same base, except for a
quantity below zero: there only the value loses its sign, not the fee. At an
entry price below zero the cost is below zero, and there the two change places:
what gains money counts as a loss in percent. The adverse percentage is negative
or zero; for a quantity below zero the favorable one is instead. Without an
entry value both cells are empty. Cumulative profit uses the initial capital and
is rounded only after adding the profits and taking the percentage. Without the
capital that cell is empty.

The largest losing trade in percent is the most negative return among the
closed trades, also where that trade earned money because its entry price was
below zero. The figures file gives the engine's result for the run, even when
only part of its list is shown.

## Bar processing

| Field | Meaning |
| --- | --- |
| `input_bars_processed` | Source-feed bars consumed, with those that a chart of days, weeks or months leaves out (`bars_outside_named_hours`). |
| `script_bars_processed` | Script-timeframe bars evaluated. Differs from `input_bars_processed` when `needs_aggregation == 1`. |

## Timeframe metadata

| Field | Meaning |
| --- | --- |
| `input_tf_seconds` | Detected (or configured) input timeframe, in seconds. |
| `script_tf_seconds` | Script timeframe, in seconds. |
| `script_tf_ratio` | `script_tf_seconds / input_tf_seconds`. |
| `needs_aggregation` | `1` if input was aggregated up to script TF; `0` if pass-through. |
| `bar_magnifier_enabled` | `1` if the magnifier ran on this backtest. |

A month has no fixed number of seconds, so its seconds read `-1`. The ratio of
a monthly chart is `1` on its own bars and `-1` if they were aggregated.

See [Timeframes](@ref timeframes) for how the runtime resolves these
values from the inputs to #run_backtest_full.

## Security diagnostics

A Pine strategy can call `request.security()` from multiple call sites.
The runtime tracks each site independently.

| Field | Meaning |
| --- | --- |
| `security_feeds_total` | Higher-TF feed bars consumed across all sites. |
| `security_complete_total` | Evaluations on completed parent bars. |
| `security_partial_total` | Evaluations on still-forming parent bars. |
| `security_diag[i]` | Per-site counters. See #pf_security_diag_t. |
| `security_diag_len` | Number of `request.security` sites. |

## Bar magnifier diagnostics

| Field | Meaning |
| --- | --- |
| `magnifier_sub_bars_total` | Sub-bars synthesized by the magnifier. |
| `magnifier_sample_ticks_total` | Sample ticks visited by the magnifier. |

A "sub-bar" is one synthetic intra-bar OHLC slice; a "sample tick" is
one fill-resolution probe within that slice. With the default
`PF_MAGNIFIER_ENDPOINTS` distribution and `magnifier_samples = 4`,
expect four sample ticks per sub-bar: `~4 * input_bars_processed` when the
magnifier walks the input bars, fewer when a Pine strategy walks
TradingView's coarser intrabars (see [Bar magnifier](@ref magnifier)).
A Pine strategy without smaller bars, as where the chart has the timeframe
of its input, walks the chart bar itself, and both counts are 0.

See [Bar magnifier](@ref magnifier) for the full sampling model.

## Trace records

Populated only when:

1. The source script contains `// @pf-trace name=expr` pragmas, **and**
2. #strategy_set_trace_enabled was called with `1` before the run.

In the explicit envelope, FULL returns the resident records unless the
optional-sequence control omits them with `captured=0, external=0` and unchanged
logical counts. SUMMARY_ONLY omits them, and STREAMED publishes them externally
with `captured=1, external=1`. The trace/name logical
counts and capture flags remain explicit in metadata.

| Field | Meaning |
| --- | --- |
| `trace[i].timestamp` | Bar timestamp (Unix ms). |
| `trace[i].bar_index` | Zero-based bar index within the run. |
| `trace[i].name_id` | Index into `trace_names`. |
| `trace[i].value` | Traced expression value on this bar. |
| `trace_names[k]` | Name string for `name_id == k`. Lifetime: until the next run on the handle, or #strategy_free. |

Trace records cost one branch per traced call when disabled — no
buffer, no formatting.

## Metrics (ABI v2)

`pf_report_t::metrics` is a `pf_metrics_t` — four embedded blocks.
Ordinary reports assemble metrics on read; selected/observer reports reuse
their captured metric block. Equity-summary recording uses execution folds
and any installed matching second-pass ratios, with completion gated as described above.
All 768 bytes, including the equity-derived ratios, must match FULL. The resident-curve fold of `set_report_mode_v1(SUMMARY_ONLY)` returns no output curve/trade array;
all four blocks match FULL bit for bit on hosts without presentation overrides and without an execution observer, configured or admitted selection window, or observed phase.
The complete per-metric reference (definitions, units, NaN rules, validation status) lives on @ref metrics.

| Block | Type | Scope |
| --- | --- | --- |
| `metrics.all` | `pf_trade_stats_t` | All closed trades. |
| `metrics.longs` | `pf_trade_stats_t` | Long trades only. |
| `metrics.shorts` | `pf_trade_stats_t` | Short trades only. |
| `metrics.equity` | `pf_equity_stats_t` | Equity-curve-derived stats (all-trades only, like TV). |

```c
typedef struct pf_metrics_s {
    pf_trade_stats_t  all, longs, shorts;
    pf_equity_stats_t equity;
} pf_metrics_t;
```

**Trade stats** (`pf_trade_stats_t`) cover counts (`num_trades`,
`num_wins`, `num_losses`, `num_even`), profit aggregates
(`net_profit`, `gross_profit`, `gross_loss`, `profit_factor`,
`expectancy`), per-trade averages and extremes (`avg_trade`,
`avg_win`, `avg_loss`, `largest_win`, `largest_loss` plus their `_pct`
twins), `commission_paid`, win/loss streaks, and bar-duration averages.
A range-end row counts like a closed one, and an entry's fee counts with its row.
In a converted script only closed rows contribute outcomes, durations and the `avg_trade` denominator,
and `metrics.all` counts each lot's entry fee once, even while the lot is open, plus the fees paid on exits.
Its gross profit sums winning rows and its gross loss is gross profit minus net profit.
The long and short blocks use rounded row shares, so their totals can differ from `metrics.all` after partial exits. The entry fees of all open lots count in the long block while the position is above zero, else in the short block, whichever way a lot was opened (recorded).
Open P&L carries no fee.
`avg_loss` and `largest_loss` are **positive magnitudes**; `avg_loss` is `gross_loss / num_losses`. `_pct`
fields use the same percent scale as the trade rows. Among all closed trades
in the block, `largest_win_pct` takes the largest positive `pnl_pct` and
`largest_loss_pct` gives the magnitude of the most negative `pnl_pct`.
`run_json` writes `null` if no return has that sign. At negative cost a money
loss can have a positive return. `avg_loss_pct` negates the mean return of
trades that lost money, so it can be negative. `avg_win_pct` averages the
returns of trades that made money. Bar-duration averages (`avg_bars_in_*`) count
**inclusively** of the entry bar: `exit_bar_index - entry_bar_index + 1`
(TV convention, validated 2026-06-12).

**Equity stats** (`pf_equity_stats_t`) cover the equity drawdown /
run-up extremes (currency + percent), `buy_hold_return`, Sharpe and
Sortino in two constructions — `sharpe_monthly` / `sortino_monthly`
(month-end resampling in the chart timezone, 2%/yr risk-free, annualized
by sqrt(12)) and `sharpe_bar` / `sortino_bar` (per-script-bar
returns annualized by observed bar density) — plus `cagr`, `calmar`,
`recovery_factor`, `time_in_market_pct`, and `open_pl`.

The C fields behind `sharpe_tv` / `sortino_tv` are
`pf_equity_stats_t::sharpe_monthly` / `sortino_monthly`; the pre-1.0 C
spelling `sharpe_tv` / `sortino_tv` of those fields was removed for 1.0.
**The serialized keys do not change**: a report dictionary still carries
`sharpe_tv` and `sortino_tv`, ruled report-schema names, so no consumer of
this schema has to change (`scripts/test_report_schema_keys.py` pins the
`metrics.equity` keys). See ADR-0001, "Deprecated public spellings".

**NaN convention:** With zero initial capital, `net_profit_pct`, `gross_profit_pct`
and `gross_loss_pct` are `NaN` in all three blocks, and so is `buy_hold_return_pct`.
`run_json` writes `NaN` as `null`.
Other examples include `profit_factor` with zero gross loss, `avg_win`
with no winning trades, `sharpe_monthly` with fewer than two monthly
returns or zero deviation, and `calmar` with zero drawdown. See the per-field doxygen
in `<pineforge/pineforge.h>` for the existing field domains; the rule below
is authoritative for `cagr` on a span under one day and when its compounded
form overflows, which that doxygen does not describe.

Report arithmetic that produces a nonfinite value, including overflow, does not end the run.
That value, and each metric that depends on it, is `null`.

For `cagr`, a measured span under one day is annualized by its simple
proportional form: `cagr` is a finite number, and the wire carries
`simple_proportional_subday` under `diagnostics.annualization.cagr`. From one
day on `cagr` keeps its compounded form unless that is not finite; the simple
form is then used and the wire carries `simple_proportional_overflow` under the
same key. `calmar` is computed from that `cagr` and carries the same string
under `diagnostics.annualization.calmar` whenever it is not null. `calmar`,
`sharpe_bar` and `sortino_bar` are not null on account of the span, and
`sharpe_bar` and `sortino_bar` have no reason key.
When the library exports `strategy_initial_capital`, the writer uses its finite
positive result as `E0`; an older library keeps the proof-based fallback
described below.

The exact public paths, native members and reason keys are, with `E` the final
equity at the final close, `E0` the initial capital and
`span_years = span_ms / (365.25 * 86400 * 1000)`; a valid run has
`span_years > 0`, `E0 > 0` and `E > 0`:

| Field (public wire key) | Path | C ABI field | Rule | Reason key path | Reason value |
| --- | --- | --- | --- | --- | --- |
| `cagr`, span under one day | `metrics.equity.cagr` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::cagr` | Simple proportional form `(E/E0 - 1) * (1/span_years) * 100`, always, when `0 < span_ms < 86 400 000` on a valid run; a finite number, never `null` on account of the span. | `diagnostics.annualization.cagr` | `simple_proportional_subday` |
| `cagr`, one day or more | `metrics.equity.cagr` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::cagr` | Compounded form `(pow(E/E0, 1/span_years) - 1) * 100`, unchanged, when `span_ms >= 86 400 000` (exactly one day included) and it is finite. | None. | None; no reason. |
| `cagr`, one day or more, compounded form not finite | `metrics.equity.cagr` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::cagr` | The simple proportional form above, used when `span_ms >= 86 400 000` and the compounded form is not finite (overflow). | `diagnostics.annualization.cagr` | `simple_proportional_overflow` |
| `calmar`, span under one day | `metrics.equity.calmar` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::calmar` | `cagr / max_equity_drawdown_pct` with the simple proportional `cagr` above; `null` at zero drawdown as before. The reason key is present exactly when the `cagr` reason key is present and `calmar` is not `null`. | `diagnostics.annualization.calmar` | `simple_proportional_subday` |
| `calmar`, one day or more | `metrics.equity.calmar` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::calmar` | `cagr / max_equity_drawdown_pct` with the compounded `cagr` above; `null` at zero drawdown as before. | None. | None; no reason. |
| `calmar`, one day or more, compounded form not finite | `metrics.equity.calmar` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::calmar` | `cagr / max_equity_drawdown_pct` with the simple proportional `cagr` used because the compounded form is not finite; `null` at zero drawdown as before. The reason key is present exactly when the `cagr` reason key is present and `calmar` is not `null`. | `diagnostics.annualization.calmar` | `simple_proportional_overflow` |
| `sharpe_bar` | `metrics.equity.sharpe_bar` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::sharpe_bar` | The observed-bar-density formula on every span; never `null` on account of the span. | None. | None; no reason. |
| `sortino_bar` | `metrics.equity.sortino_bar` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::sortino_bar` | The same density scaling with downside deviation, on every span; never `null` on account of the span. | None. | None; no reason. |
| `sharpe_tv`, `sortino_tv` (not in the set) | `metrics.equity.sharpe_tv`, `metrics.equity.sortino_tv` (`metrics.equity` only; absent from `summary` and `metrics.all`). | `pf_equity_stats_t::sharpe_monthly`, `pf_equity_stats_t::sortino_monthly` | Calendar-month returns with fixed sqrt(12), independent of `span_ms`; existing null domain. | None. | None; no reason. |

No field other than `cagr` and `calmar` receives an annualization reason.
In native `ReportC` and C ABI `pf_report_t`, these members are inside
`metrics.equity`; a defined absence is a NaN and carries no reason, and neither
form of `cagr` or of `calmar` carries one. The
separate runner JSON uses `metrics.equity.cagr`, `metrics.equity.calmar`,
`metrics.equity.sharpe_bar` and `metrics.equity.sortino_bar` for the four
fields, encoding an absence as the string `"NaN"` with no reason.
Its monthly keys are `metrics.equity.sharpe_monthly` and
`metrics.equity.sortino_monthly`, with the same string encoding for an absence.

The span is `span_ms = equity_curve[-1].time_ms - equity_curve[0].time_ms`:
the last equity-curve point's `time_ms` minus the first point's, using the
script-bar OPEN timestamps in UTC epoch milliseconds and an unsigned
difference before conversion to double. The clock is independent of elapsed
wall time and the chart timezone. In selected-window mode, point 0 is the
anchor at the requested start T, so the span starts at T even if the first
window bar is later. A positive span strictly less than one day
(`0 < span_ms < 86 400 000`) gives `cagr` its simple proportional form;
exactly one day and more keep the compounded form unchanged, with no reason
unless that form is not finite. Empty curves, nonpositive spans, nonpositive
capital and nonpositive final equity keep their existing absences without
a reason. The reason object is present only when `cagr` took a simple form and is
outside the canonical result digest, which still has exactly
135 scalar leaves. It has the key `cagr` and, when `metrics.equity.calmar` is
not null, the key `calmar` with the same string; `calmar` is null at zero
drawdown, and then has no key. `sharpe_bar` and `sortino_bar` have none on any
span. If `cagr` took its compounded form, `diagnostics.annualization` is absent,
whatever `calmar` is.

On a valid run no span makes `cagr`, `calmar`, `sharpe_bar` or `sortino_bar`
null: `calmar` and the bar ratios keep their own existing domains (zero
drawdown; fewer than two returns, or zero deviation), which carry no reason.
The sub-day form evaluates no power, so it cannot overflow. From one day on the
compounded form is evaluated first and, when it is not finite, the simple form is
used. Any other computed nonfinite result, including a simple form that is
itself not finite, is `null` in its own field, for example
`metrics.equity.cagr`, and the run goes on.

The two forms are not on one scale, and the switch between them has a known,
accepted consequence: a ranking of runs by `cagr` can invert against a ranking
by return across a switch. For the same return the compounded form is far above
the simple form on spans under a year, so a run just over one day can outrank a
run just under one day that gained more; and a run whose compounded form just
overflows takes the simple form, many orders of magnitude below the compounded
value of a run with a slightly smaller return. The reason key tells a reader
which form produced a value. The inversion is rare in practice.

For a sub-day run, the relevant JSON members are (a seven-minute curve that
falls from 10,000 to 9,800 and rises to 10,800, so `cagr` is
`0.08 * (1 / span_years) * 100`, the maximum equity drawdown is 2 percent and
`calmar` is `cagr / 2`, both rounded here):

```json
{
  "metrics": {
    "equity": {
      "cagr": 601097.14,
      "calmar": 300548.57
    }
  },
  "diagnostics": {
    "annualization": {
      "cagr": "simple_proportional_subday",
      "calmar": "simple_proportional_subday"
    }
  }
}
```

The report writer names the form from the curve it holds: under one day a finite
`cagr` on a positive span is flagged, and from one day on it repeats the kernel's
compounded arithmetic on the curve's marks and flags the run when that value
is not finite. When the library exports `strategy_initial_capital`, the writer
calls it once for the run's handle and uses its finite positive result as the
engine's stored `E0`; the first-mark proof is no longer needed. An older
library without that export, or an invalid exported value, keeps the existing
proof: the selected-window anchor or an ordinary first mark with no open profit
and no trade entered at bar 0. On that compatibility path, a run of one day or
more with an unproven first mark still reports the kernel's simple proportional
`cagr` without the `simple_proportional_overflow` flag. It adds the `calmar` key
beside the `cagr` key from `metrics.equity.calmar` alone: the same string when
that value is not null, no key when it is null.

`sharpe_bar` / `sortino_bar` use their observed-density construction on every
span, and `sharpe_tv` / `sortino_tv` retain calendar-month
resampling with fixed sqrt(12), independent of the measured span. The monthly
pair is already null on sub-day spans and receives no extra reason. Any
overflow outside `cagr`, and a `cagr` overflow that the simple form does not
absorb, are `null` in the field they
belong to and carry no reason. A calculated value of an executed trade or an
equity mark follows the same rule. See the [revision 3.1 clarification](../design/selected-window-wire-v1.3-revision-3.1.md)
for the field set and wire placement.

## Equity curve (ABI v2)

Each script bar has one `pf_equity_point_t` showing equity at the bar's close.
A converted script's shows equity right after the bar's last fill at that
fill's price, or at the close if there was no fill.

```c
typedef struct pf_equity_point_s {
    int64_t time_ms;       /* script-bar OPEN timestamp (Unix ms) */
    double  equity;        /* initial_capital + net_profit + open_profit */
    double  open_profit;   /* gross open P&L at the point's price */
} pf_equity_point_t;
```

On the ordinary legacy/FULL owning-array route, `equity_curve_len` equals
`script_bars_processed` on a completed `KernelRecorded` run (an exception,
cooperative abort or other failure mid-run can truncate the recorded prefix —
check `strategy_get_last_error`). A
bare native host using the default `HostRecorded` policy has no kernel-owned
curve. The array is heap-allocated and freed by #report_free. Note the length
field is `int64_t`, not `int`.

SUMMARY_ONLY and STREAMED set the resident pointer/length to NULL/0 while
`metadata.equity_curve.logical_count` records the presented logical point
count. SUMMARY_ONLY explicitly sets `captured=0`; STREAMED sets
`captured=1, external=1` for an enabled curve. Selected M+1 counts include
the anchor. Neither an empty array nor the logical count certifies success:
inspect completion/status and the capture flags.

## Recorded outputs (outside the report)

What a module records besides its trades -- values kept per bar, values kept
once per run, events with an optional message -- is not part of
`pf_report_t`, and recording changes no field of it. A caller reads the record
through the `strategy_outputs_*` functions (@ref pf_outputs) after a batch, or
between a stream's inputs; the record's rules are in `docs/outputs.md`.

That describes the legacy/FULL route. In SUMMARY_ONLY the versioned contract
keeps bounded manifest/constants/hlines but captures no row-time, series or
event history; logical row/event counts appear in envelope metadata. STREAMED
publishes the enabled histories externally. Neither mode promises that the
legacy owning output accessors provide an arbitrarily sized resident array.

`docker/run_json.py --outputs` writes the record into its JSON report as an
`outputs` key, just before `fingerprint`, and marks the run with
`"outputs": true` in `applied_runtime` and in the fingerprint's
`provenance.runtime`; without the flag the report is unchanged:

| Key | Content |
|---|---|
| `schema_version` | `"pineforge-outputs/v1"` |
| `message_format` | the manifest's message format, `"pineforge/v1"` |
| `manifest_sha256`, `manifest` | the SHA-256 of the manifest bytes the module returned, and the parsed manifest |
| `bars` | `open_ms`, `close_ms`: one entry per recorded row |
| `series` | one `{slot, output, values}` per slot the manifest lists, in slot order |
| `constants` | one value per run-constant index |
| `hlines` | one `{output, price}` per horizontal-level output: the run constant the manifest names |
| `events` | `{sequence, output, bar_index, bar_open_ms, bar_close_ms, ordinal_in_bar, phase, value, message}`, and `freq` on an alert output's events; `phase` is `batch`, `warmup` or `realtime` |

A double that is not finite is `null`, as everywhere in the report; so is a time
equal to `INT64_MIN` and a run constant never written (an hline price in a run
with no rows). A value whose manifest encoding is `rgba-u32` (a colour) is
written as an integer. With `--bench` the timed runs record too, so the timing
includes recording. `--outputs` on a module that records nothing is the
harness's coded failure line, code `outputs_rejected` (reason `not_declared`),
exit status 1 (@ref run_failure_codes).

## Lifetime and ownership

Every heap pointer in `pf_report_t` is freed by a single call to
#report_free:

```c
pf_report_t r = {0};
run_backtest(s, bars, n, &r);
/* ... use r ... */
report_free(&r);   /* frees trades, security_diag, trace, trace_names,
                      equity_curve, broker_state_hash */
```

@warning `trace_names` points into a string table owned by the **strategy
handle**, not the report. The pointer is valid until the next run on, or #strategy_free of, the
handle that produced it: each run clears the table. If you keep trace data past
that, copy the strings out first.
