# ABI stability {#abi_stability}

@tableofcontents

PineForge follows **semantic versioning** at the C ABI level. This page
is the contract that lets a strategy `.so` compiled today keep working
against tomorrow's runtime — and tells you when it won't.

## The guarantee

From 1.0.0, within one `PINEFORGE_VERSION_MAJOR` (the
[public contract](public-contract.md) is the full statement):

- **`PF_ABI_VERSION` is 10.** Rebuild for the order machine, native margin call
  notice and pending order mirror. The full native callback table accepts
  `on_close_units` for host-sized closes and `on_precommit` for settlement
  decisions. Earlier table lengths require both slots to be `NULL` wherever
  present. The loader refuses modules stamped 9 or earlier. Stamp
  7 added `requested_qty_percent` to `PlacementSnapshot`. Version 1.15.0 raised the stamp to 6 when
  `pf_native_run_spec_v1` gained `limit_fill_penetration_ticks`; version 1.8.0
  raised it to 5 for the native order layouts. Earlier 1.x releases used ABI 4.
  <!-- expectation corrected: 9 -> 10, because the order machine, native margin notice and pending order mirror require a rebuild. -->
  The move to 2.0.0 includes the country, session corrections and holidays
  in the native specification, `pf_trade_t::entry_commission` and the sink
  summary's `open_count`. Update trade array mirrors before reading a report.
  Within one major version, the following layout guarantees apply:
  The layouts a caller allocates or strides over (`pf_report_t`, `pf_trade_t`,
  the metrics structs) do not change; a size-prefixed native struct grows
  only by an appended tail.
- **`extern "C"` functions are append-only.** New functions may be added;
  existing ones are never removed or renamed.
- **Enum values** are **stable**. New enumerators may be added; existing
  values never change. One exception, released in 1.5.0:
  `RunFailureCode` in the installed C++ header
  `include/pineforge/run_failure_codes.hpp` is renumbered, and 36 of the 38
  codes released in 1.4.0 get new numeric values (`none` and the first two
  codes keep theirs). A run-failure code crosses the C boundary by its name,
  never by its number, so a caller that reads code names is unaffected; C++
  code that stores or compares the numbers must be rebuilt against the new
  header.

Before 1.0 a MINOR release could grow a caller-visible struct: v0.13.0
appended `pf_trade_t::open_at_end`, and the ABI v4 fields of `pf_report_t`
were appended between v0.13.1 and v1.0.0. Each growth bumped `PF_ABI_VERSION`, so a consumer checks
`pf_abi_version() == PF_ABI_VERSION` before it runs a strategy.

`pf_plan_selected_primary_v1` answers differently from 2.0.0 on. Up to 1.16.0 it
refused a start, an end or a fed start inside a chart bar with status 3 and
named the chart openings around it. It takes all of them now, with status 0, and
the last bar of the range is whole. A program that learned the openings from
status 3 reads `bound` at status 0 instead: 1 says that no chart bar opens at
the end, 2 the same of the fed start. `value_ms`, `previous_boundary_ms` and
`next_boundary_ms` then hold that time and the openings before and behind it.
With both at openings `bound` is -1. The start is not named.

Which parts of a run its two state numbers cover stands in the [native engine](native-engine.md),
section *What the continuation and the broker-state hash fold*.

## What this means in practice

A strategy `.so` contains its own statically linked runtime (`libpineforge.a`).
A C consumer passes the opaque strategy handle back to the module; it does not
need to know the script host's layout.

| Scenario | Outcome |
| --- | --- |
| A consumer uses only the C ABI of a strategy library, including one built with older headers. | If `pf_abi_version()` matches the consumer's `PF_ABI_VERSION`, use the functions the library provides. The C loader checks the version before binding those functions (`docker/run_json.py:1826`); probe a newer symbol with `dlsym` first. |
| A 2.0.0 consumer loads a strategy library stamped 7, the stamp of 1.16.0. | Refused at the ABI mismatch check; rebuild the library against matching headers and archive. |
| A 1.15.0 consumer loads a strategy library stamped 5. | Refused at the ABI mismatch check; rebuild the library against matching headers and archive. |
| A 1.8.0 consumer loads a strategy library stamped 4. | Refused at the ABI mismatch check; rebuild the library against matching headers and archive. |
| Consumer and library from different majors, or from different 0.x minors. | **No guarantee.** Check `pf_abi_version()` and rebuild. |
| A generated strategy or native host is compiled with headers from one release and linked with the archive from another. | **Not supported.** The host's private layout can change between releases. Rebuild the C++ object with the headers that match the archive. |

Our programs name both numbers in a refusal at the ABI mismatch check. They say that
the strategy's library was built with another version of PineForge than the program,
and to compile the script again with this version.

`pineforge-live` (`runner/main.cpp`) opens the module, checks the C ABI,
and requires `strategy_stream_api_version()` to return 1.
Before creating a strategy, it compares the module's optional layout stamp
with `PF_STREAM_ENGINE_LAYOUT_VERSION`.
A different nonzero stamp is refused with the same words, behind
`strategy engine layout mismatch`. A ledger belongs to one library, so the
refusal asks for a new `--ledger`, too. If the stamp is absent or zero, the
runner uses the module's C report function.
A matching stamp lets the runner read the engine base and its execution
consumer directly. Build the module and runner from the same release for
that path: the runner trusts the module's declaration of its layout.

## How it's enforced

Four layers:

1. **Compile-time `static_assert`s** in `src/c_abi.cpp` pin the size and
   key field offsets of the structs the header shares with the runtime
   (`pf_bar_t`, `pf_trade_tick_t`, `pf_trade_t`, `pf_report_t`,
   `pf_security_diag_t`, `pf_trace_entry_t`) to their internal C++ twins,
   and `pf_equity_stats_t` / `pf_metrics_t` to literal offsets and sizes;
   a drift there fails the build.

2. **Visibility hygiene** — `libpineforge.a` is built with
   `-fvisibility=hidden -fvisibility-inlines-hidden`. Only symbols
   tagged `PF_API` (visibility=default) appear in any final `.so` that
   links it. Internal C++ classes (`NativeStrategyHost`, `ta::*`,
   `pineforge::internal::*`) stay hidden.

3. **CI check** — `scripts/check_c_abi_runtime.py` pins the exported name
   sets and declaration counts (names, not signatures) in `ci_preflight`
   and every `ci_verify` profile. Strategy-side parity is checked by
   `scripts/check_corpus_parity.sh` against the private `corpus/` submodule.

4. **Module stamp check** — the public Unix CTest row
   `test_strategy_module_abi_epoch` loads synthetic modules through
   `docker/run_json.py::load_strategy`. It requires the typed ABI mismatch,
   both version numbers and zero strategy entry point calls for mismatched
   stamps. It accepts the current header stamp (10).
   <!-- expectation corrected: 9 -> 10, because the order machine, native margin notice and pending order mirror require a rebuild. -->
   Dynamic-loader resolution and initializers precede this function-based stamp check.

A further check holds the stamps themselves to those layouts before a change
merges. The preflight stage `abi-pin-guard` (`scripts/check_abi_pin_guard.py`)
compares the commits of a pull request. It fails a change that adds, removes or
alters one of the first layer's size, offset or alignment assertions on a
`pf_*` type, or the members of a `pf_*` struct or union in
`include/pineforge/pineforge.h`, without strictly raising `PF_ABI_VERSION`. It
also fails a change that alters the layout of `NativeStrategyHost`, of
`NativeExecutionConsumer` or of a kernel type either class reaches, without
strictly raising `PF_STREAM_ENGINE_LAYOUT_VERSION`. Each stamp is judged alone,
and neither may fall. The stage reads declarations, not sizes: a member that is
added, removed, renamed, retyped or reordered counts even where the size of its
type stays the same.

The live layout stamp is also tied to a measurement. The CTest row
`test_stream_engine_layout` measures the size of both classes and the offset
and size of each member that `pineforge-live` reads through a stamped module's
handle, and compares them with `tests/stream_engine_layout_pins.inc`, the
numbers measured for the header's stamp on Linux x86_64 with GNU libstdc++. A
layout that moved under an unchanged stamp fails the row, and the stage refuses
a change of those pins that does not raise the stamp. The section "Stamp guard
for the C ABI and the engine layout" of `docs/ci.md` describes the range the
stage reads, the row and what both leave to review.

### Trade totals

`strategy_set_trade_totals_fd_v1` binds a borrowed file to the report. Each
array or streamed trade has a record at its global row index, written before
any retirement. The first eight bytes hold the sum of signed trade profits in
booking order less the entry fees still open, as a native double. The next
eight hold the number of closes before the lot
opened as a native unsigned integer. A partial close leaves the unallocated
share of the paid entry fee on the surviving units. Each terminal mark adds its
own presented profit to the sum of closes, independently. Check for the symbol
and require exactly `total_trades * 16` bytes after a successful run.
The companion requires neither a new `pf_trade_t` stride nor a new T schema.

### Report replay accessors

The append-only nonvirtual function
`strategy_net_profit_sum(pf_strategy_t)` returns the raw
`BacktestEngine::net_profit_sum_` value used by the opt-in report replay
extension. A null handle returns `NaN`. The function was added under
runtime ABI version 5 and appends no fields to any existing C struct,
including `pf_report_t`, `pf_trade_t`, `pf_equity_point_t`, or report sink
receipts. It reads the accumulator directly before or after report retrieval,
without summing report rows or using the Pine shadow accessor.
`strategy_report_pointvalue` exposes the effective report operand and returns
`NaN` on NULL. `strategy_set_report_replay_v1(s, path, run_id)` copies the
companion configuration while idle; NULL path disables it. Both strings are
bounded to 64 KiB before allocation. Setter results are 0 (accepted), -1
(invalid argument), -2 (streaming), or -3 (active call or retired history).
Consumers feature-probe the exports before requesting the opt-in `replay`
namespace or separate `pf-report-replay/v1` companion. The C++ implementation
adds no virtual method. Its private report sidecar follows the existing
report-sink output hash waiver; trading state and broker hashes are unchanged.

`pf_report_cache_stats(s, &resident_bytes, &allocation_bypass_count)` adds one
runtime symbol for the admitted run's command-cache and ledger diagnostics.
Residency sums each live allocation owner once, including the ledger's fixed
workspace, private directory and entry pages. The bypass count includes released
command owners and each sticky ledger allocation failure. Admission resets the
run's accounting. Query after report finalization and before strategy release;
NULL handles/outputs or aliased outputs return -1 with both outputs unchanged.
This query adds no fields to existing C structs, including the 72-byte
`pf_report_sink_diagnostics_v1`. The current module uses ABI 10. Older modules can lack the symbol;
`run_json` skips it and otherwise emits the bypass reason/count only when
the count is positive.

`strategy_get_run_warnings(s)` is an additive, non-mutating runtime accessor,
behind `PINEFORGE_HAS_RUN_WARNINGS_V1`; feature-probe the symbol in older modules.
It returns the current run's canonical UTF-8 JSON warning array, ordered by
site identity and code, without creating consumer state. Before a run or after
a later attempt refused before admission it returns `[]`; a live stream keeps
its warnings readable after a batch call refused over it. The borrowed string
is valid until the next run, stream-begin or setter on the handle, or its
destruction. NULL is returned only for a NULL handle. Collection failure reads
`[{"args":{},"code":"run_warnings_unavailable"}]`, never an empty array.
Warnings do not change values, trades, execution status, failure accessors or
state hashes. The accessor adds no C struct and changes neither existing C
layouts nor installed host class layouts. In 1.14.0, the accessor left the
public ABI and the stream layout at 5. `strategy_write_run_warnings_v1(s, write, context)`, behind `PINEFORGE_HAS_WRITE_RUN_WARNINGS_V1`, hands out the same text in pieces and keeps none of it; feature-probe the symbol in older modules. Use it for a run whose warnings can be long: `calc_on_every_history_tick` adds a row for each chart bar. It returns 0 when all of the text was written, the first nonzero answer of `write`, or -1 for a NULL argument or a text that can't be read to its end.

`strategy_set_account_currency_fx_scalar(s, rate)` is an additive runtime
setter; feature-probe the symbol in older modules. It installs the host's
scalar account-currency rate, in account-currency units per one unit of the
symbol's quote currency, and marks it as supplied by the host. A finite
positive rate returns 0, and 1.0 counts: an explicit 1.0 is host data, the
default 1.0 is not. Any other value restores the 1.0 ledger fallback, clears
the mark and returns -1, as do a NULL handle and a call made once
`strategy_stream_begin` has run. The `account_currency_fx` key of
`strategy_set_syminfo_metadata` installs through the same rule, and
`strategy_set_account_currency_fx_series` remains the timestamped curve.

`strategy_set_currency_rate_series(s, from, to, times, rates, count)` is an
additive runtime setter; feature-probe the symbol in older modules. It installs
the rates of one pair of currencies, `to` units for one unit of `from`, each from
its time on. The same pair again replaces its rates and `count == 0` takes it
out. It returns -1, and changes nothing, for a NULL handle, an invalid code, the
same code twice, invalid arrays, a call during a run and a host with no source
layer. The two setters above are its short form for the pair from the chart
symbol's currency to the account's, and go before the same pair handed in by
name.

The source host's `strategy_convert_to_account`, `strategy_convert_to_symbol`,
`request_currency_rate` and `request_bar_in_currency` share the
`currency_conversion` lookup (`src/source/pine_strategy_host.cpp:8112`). For two
different currencies it reads the pair as the call names it, else the pair
turned round, whose rate it divides by, at the chart bar's open, and inside
`request.security` at the open of the requested bar. For the close of a week or a
month on a shorter chart `currency =` reads at the open of its last day. The lookup never makes a
rate out of two pairs, and never substitutes the ledger's 1.0 fallback for a
missing one. If the lookup fails, the direct conversion helpers stop the run
with `currency_conversion_rate_unavailable`, as does a required
`request.currency_rate` ([run-failure codes](@ref run_failure_codes)). With
`ignore_invalid_currency`, and for a requested bar that opens before the pair's first
rate, it returns `na` and warns instead. Generated
`strategy.convert_to_account` and `strategy.convert_to_symbol` calls that use
`strategy_convert_identity_or_warn` return the converted amount where the lookup
has an answer, else the input value, or `na` on a bar
before the first rate of the pair; the helper warns
once per call site when it cannot read a required rate. The same currency on
both sides needs no rate.

For broker accounting, the Pine host looks for a v1 capabilities receipt when
the chart has a valid quote code and the host supplied either a scalar other than
1.0 or a curve. An omitted `currency` is recorded as `currency.NONE` and
uses the chart's quote currency. If the resolved account and quote codes
match, the broker leaves both the scalar and the curve unused. The broker
still uses the supplied FX for a different account code or for a module
that does not advertise v1 capabilities. Without either of the two, the broker
takes the rates of the pair that joins the chart's quote currency and the account
code of the receipt.

The handle retains the supplied FX for reuse. The broker-state hash
distinguishes a supplied scalar from the default and, when the broker leaves
FX unused, includes the retained scalar and curve. It also distinguishes the
pairs that were handed in by name.

The scalar setter adds no C struct and changes neither existing C layouts nor the
size of an installed host class; the public ABI and the 1.14.0 stream layout
both remained at 5.

## Symbol inventory

The counts below describe the current API, including recorded outputs and the report sink.

The stable inventory contains 147 compiled-strategy `PF_API` declarations
(127 implementations in `src/c_abi.cpp` plus twenty generated declarations)
and 46 native-host declarations. A module supplies the generated symbols it
supports; a script that declares
`use_bar_magnifier = true` also exports `strategy_declares_bar_magnifier`, and a
module that records outputs its three outputs exports. `nm -gU` also reports libc++'s
`std::piecewise_construct`. On Linux `nm -D` shows a weak `operator new` too: it lets a run
whose memory is used up [go on in files](@ref memory_heap), and a program's own definition
goes before it. No project-internal C++ symbol is exported. The grouped table below is a guide,
not the complete inventory:

| Symbol | Group |
| --- | --- |
| `strategy_create` | @ref pf_lifecycle |
| `strategy_free` | @ref pf_lifecycle |
| `run_backtest` | @ref pf_lifecycle |
| `run_backtest_full` | @ref pf_lifecycle |
| `report_free` | @ref pf_lifecycle |
| `strategy_closed_trade_entry_incarnation` | @ref pf_lifecycle |
| `strategy_closed_trade_entry_comment` | Closed-trade entry comment over the report row space (@ref pf_live) |
| `strategy_set_input` | @ref pf_config |
| `strategy_set_override` | @ref pf_config |
| `strategy_set_magnifier_volume_weighted` | @ref pf_config |
| `strategy_metrics_only_capability_v1` | Optional native module certification probe |
| `strategy_set_metrics_streaming_v1` | Optional metrics preference (`engine.hpp`, runtime) |
| `strategy_metrics_extent_receipt_v1` | Optional metrics route receipt (`engine.hpp`, runtime) |
| `strategy_set_trace_enabled` | @ref pf_config |
| `strategy_set_trade_start_time` | @ref pf_config |
| `strategy_stream_begin` | @ref pf_streaming |
| `strategy_stream_push_tick` | @ref pf_streaming |
| `strategy_stream_push_calculation` | @ref pf_streaming |
| `strategy_stream_push_ticks` | @ref pf_streaming |
| `strategy_stream_advance_time` | @ref pf_streaming |
| `strategy_stream_end` | @ref pf_streaming |
| `strategy_stream_fill_report` | @ref pf_streaming |
| `strategy_set_chart_timezone` | @ref pf_config |
| `strategy_set_syminfo_timezone` | @ref pf_config |
| `strategy_set_syminfo_session` | @ref pf_config |
| `strategy_add_syminfo_session_correction` | @ref pf_config |
| `strategy_add_syminfo_session_holiday` | @ref pf_config |
| `strategy_set_syminfo_mintick` | @ref pf_config |
| `strategy_set_syminfo_pointvalue` | @ref pf_config |
| `strategy_set_syminfo_metadata` | @ref pf_config |
| `strategy_set_account_currency_fx_series` | @ref pf_config |
| `strategy_set_account_currency_fx_scalar` | @ref pf_config |
| `strategy_set_currency_rate_series` | @ref pf_config |
| `strategy_set_aux_security_feed`, `strategy_set_aux_security_feed_borrowed_v1` | Finer bars for `request.security` on the chart's symbol, copied or lent |
| `strategy_set_chart_bars` | The chart's own bars, for a run whose input is finer than the chart |
| `pf_ta_lookback_limit_set_checked`, `pf_array_elements_limit_set_checked`, `pf_matrix_elements_limit_set_checked`, `pf_map_pairs_limit_set_checked` | Set the series-length TA lookback policy, or where each array, matrix or map of a program ends, before creating a strategy |
| `strategy_configure_native_fx_curve_v1` | @ref pf_lifecycle |
| `strategy_get_last_error` | Diagnostics |
| `strategy_get_last_error_code` | Diagnostics (@ref run_failure_codes) |
| `strategy_get_last_error_args` | Diagnostics (@ref run_failure_codes) |
| `strategy_get_run_warnings`, `strategy_write_run_warnings_v1` | Observational warnings of the current run, whole or in pieces |
| `pf_report_cache_stats` | Per-run command-cache and ledger resident bytes and allocation bypasses |
| `pf_version_get` | @ref pf_version |
| `pf_abi_version` | @ref pf_version |
| `pf_version_string` | @ref pf_version |
| `strategy_outputs_set_enabled` | @ref pf_outputs |
| `strategy_outputs_series_count` | @ref pf_outputs |
| `strategy_outputs_bars_len` | @ref pf_outputs |
| `strategy_outputs_bar_times_copy` | @ref pf_outputs |
| `strategy_outputs_series_copy` | @ref pf_outputs |
| `strategy_outputs_events_len` | @ref pf_outputs |
| `strategy_outputs_event_get` | @ref pf_outputs |
| `strategy_outputs_events_clear` | @ref pf_outputs |
| `strategy_outputs_constants_copy` | @ref pf_outputs |
| `strategy_outputs_api_version` | @ref pf_outputs (a recording module's own) |
| `strategy_outputs_manifest` | @ref pf_outputs (a recording module's own) |
| `strategy_signal_safety_receipt` | @ref pf_outputs (a recording module's own) |
| `pf_report_sink_version` | Report sink version |
| `strategy_set_report_sink_v1` | Report sink path configuration |
| `strategy_set_report_sink_fd_v1` | Report sink borrowed stream configuration |
| `strategy_report_sink_receipt_v1` | Report sink counts, digest and completion |
| `strategy_report_sink_summary_v1` | Report-only T-row folds and nonfinite validation |
| `strategy_net_profit_sum` | Raw realized P&L of every booked cut |
| `strategy_report_pointvalue` | Effective replay pointvalue |
| `strategy_set_report_replay_v1` | Separate opt-in replay companion configuration |
| `strategy_set_trade_totals_fd_v1` | Trade totals in report order |
| `pf_report_rows_take_v1` | Rows and recorded values of a report file as JSON text, with those of a replay's file (`report_sink.h`) |
| `strategy_memory_plan_v1` | Bytes a run needs, read before it starts (`memory_plan.h`, @ref memory_before) |
| `pf_heap_files_v1` | Whether a run whose memory is used up can go on in files, and what has gone there (`memory_plan.h`, @ref memory_heap) |
| `pf_heap_files_own_limit_v1` | The former limit behind one that the host has set for itself (`memory_plan.h`, @ref memory_heap) |
| `pf_bar_csv_read_v1` | Bars out of CSV text (`bar_csv.h`) |

The optional metrics group is separate from those stable inventory counts.
`strategy_set_metrics_streaming_v1` and `strategy_metrics_extent_receipt_v1`
are implemented in `engine_report.cpp`. The new module-owned export has this
signature:

```cpp
extern "C" int32_t strategy_metrics_only_capability_v1(void) noexcept;
```

Every `PINEFORGE_EXPORT_NATIVE_STRATEGY(Host)` expansion defines it. A loader
must call the probe: **0** (`MetricsStreamingStatusV1::Ok`) means that exact
host certifies the adapter, and **-1** (`NotImplemented`) means it does not.
A missing symbol, unknown declaration or throwing declaration reader keeps
the actual curve. The probe takes no strategy handle or caller-supplied proof,
allocates no handle, and does not change preferences or run state.
`scripts/check_c_abi_runtime.py` pins the macro's nine definitions and its one
optional declaration separately from the runtime implementations in the
stable inventory above.

Certification is an explicit specialization of
`pineforge::native_module::MetricsPlainHostV1<Host>`. Its static
`declaration()` returns `std::optional<MetricsPlainDeclarationV1>`; the
unspecialized trait returns `std::nullopt`. Certification is not inherited
by subclasses. It attests the actual builtin presenter, marks and scheduler,
absence of security/lower-timeframe/magnifier sites, the declared calculation
trigger, one final metric point per passthrough input bar without an anchor,
and deterministic whole-run replay on a fresh handle with identical settings
and frozen input. The wrapper refuses private tail/probe setter overrides.

An On request that omits both Returns and Curve can prepare this adapter
inside `run_backtest` or `run_backtest_full`, after the native spec is staged.
Admission uses the staged spec and invocation, and native begin checks the
actual run shape again before dropping any curve point. In particular,
selected windows and intrabar paths remain on the curve route. The planned
extent uses the input count and endpoint times only under the certified
one-point-per-input schedule. Attempt tokens are fresh, input generation
hashes the frozen bar words, the view binds that generation and extent to the
native spec digest, and preparation receives the same four identity words.

An Ok capability does not promise Streaming for every request. Read the
versioned extent receipt after execution; a `LegacyRerun` attempt publishes
an empty report and requires the loader to discard it and run a fresh
authoritative handle with streaming Off. Preserve the original failure and
stop boundary when recovering a stopped run. Existing request defaults
(On, need mask `0x7f`), signatures, `PF_ABI_VERSION` and report/receipt layouts
are unchanged. Uncertified hosts and Off requests do not call admission or
preparation.

Sixteen per-strategy exports include the five create/run/free lifecycle
functions. The 127 runtime implementations, including the
closed-trade incarnation accessor, are force-linked into each strategy library,
so consumers resolve the same complete ABI from the strategy `.so`. All
additions remain covered by the minor-version append-only guarantee.

You can verify this against any strategy `.so`:

```bash
nm -D --defined-only my_strategy.so | awk '$2=="T"{print $3}' | sort
```

## Sequential fd report sink

Include `<pineforge/report_sink.h>` for the additive
`pf_report_sink_fd_v1` descriptor and `strategy_set_report_sink_fd_v1`.
`pf_report_sink_version()` and the wire format both remain at version 1.
The module stamp is `PF_ABI_VERSION` 10. Choosing the fd transport instead
of the path descriptor does not change the report, trade or receipt layouts.
<!-- expectation corrected: 9 -> 10, because the order machine, native margin
notice and pending order mirror require a rebuild. -->

| Field | Type | Offset |
| --- | --- | --- |
| `struct_size` | `uint32_t` | 0 |
| `version` | `uint32_t` | 4 |
| `fd` | `int` (32 bits) | 8 |
| `run_id` | `const char*` | 16 on LP64; 12 on ILP32 |

The descriptor is 24 bytes on LP64 and 16 bytes on ILP32. Set `struct_size`
to `sizeof(pf_report_sink_fd_v1)` and `version` to 1. `run_id` is copied;
NULL means the empty string. Pass the actual inherited fd number: the library
has no default number. The jailed wrapper's convention is fd 4 for the sink;
fd 3 remains the selected phase-receipt channel and fd 5 belongs to the
separate scratch arena.

The fd must be a FIFO's write end or an AF_UNIX `SOCK_STREAM` socket. Either setter replaces the one
installed sink; NULL through either removes it. Both return 0 on acceptance, -1 for a bad handle,
descriptor prefix, negative fd or invalid scratch-arena environment, -2 during a stream and -3
during a batch run or report capture. NULL also returns -3 while an idle handle holds a completed
run's scratch curve or sealed rows, except that a completed fd generation detaches and keeps its
receipt and summary. Run-begin validation and write errors use the typed `report_sink_failed` path.
The caller keeps the fd open through execution and capture, then closes it to signal EOF; the engine
never duplicates or closes a borrowed fd, even on failure, replacement or handle destruction.

The fd route uses the same canonical line builder, hash, LF framing, 1 MiB
line rule, fixed 64 KiB buffer and receipt as the path route. It performs only
sequential writes, retries partial writes and EINTR, and waits in `poll()` on
EAGAIN. It opens no file, seeks nowhere and derives no scratch directory.
Only successful capture writes the trailer, as the final line; an aborted
or failed run has no valid trailer. A trusted finalizer consumes the stream.

Sockets use `send(..., MSG_NOSIGNAL)`. A FIFO host must ignore SIGPIPE
(Python does by default; a C host calls `signal(SIGPIPE, SIG_IGN)`) so a
closed reader becomes `report_sink_failed`. The library does not change
process-wide SIGPIPE handling. A successful new inherited-arena attach sets SIGXFSZ to `SIG_IGN` process-wide; detach does not restore it. Hosts relying on their SIGXFSZ handler or default termination must account for this before attaching an arena.

For a [result file](@ref result_file) `report_sink.h` has two larger descriptors,
`pf_report_sink_blocks_v1` for a path and `pf_report_sink_fd_blocks_v1` for a
stream. The first member, `sink`, is the descriptor of the text form, with the
size of the whole in `struct_size` and 2 in `version`. Its address goes to the same
two setters. The receipt keeps its layout; its `reserved[0]`, which stays 0 for the
text form, says which tables the file has. A library from before 2.0.0 answers -1.

## Report sink summary receipt

The additive `strategy_report_sink_diagnostics_v1` query supplies annualization
provenance without reading the sink back. Its descriptor in `report_sink.h`
is 72 bytes: `struct_size`/`version` at 0/4, `count_e` at 8, first and last
`pf_equity_point_t` at 16/40, `trade_at_start` at 64 and `complete` at 68.
The points are the emitted E endpoints; `trade_at_start` folds whether any
emitted T has `entry_bar_index <= 0`. It publishes only after the trailer.
Missing, failed, aborted or unstarted generations return zeros/incomplete.
Initialize size/version=1; a bad handle, pointer, size or version returns -1
without changing the output. This separate query preserves both existing
receipt layouts, wire bytes and broker hashes.

Jailed hosts additionally call `strategy_require_report_scratch_arena_v1`
before execution. The engine validates/attaches the inherited fixed-fd-5
arena. On Linux, admission requires a sealed memfd whose seal mask contains
`F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL`; `F_SEAL_EXEC` and other
non-write seals may be added, for example by `MFD_NOEXEC_SEAL`. A mask
containing `F_SEAL_WRITE` or `F_SEAL_FUTURE_WRITE` is refused at attachment.
The sealed-memfd admission requirement and write-seal refusal hold regardless
of `PF_SCRATCH_ARENA_JAILED`. Off Linux, admission accepts any attached arena.
An invalid or missing arena returns the handle's typed
`report_sink_failed`/`arena_backing` before execution: the run never started.
The Python host emits exit status 1, `code` `report_sink_failed`, `args`
`{"reason":"arena_backing"}` and top-level `reason` `arena_backing`, with no
strategy report or trades. The engine never creates backing. `run_json.py`
refuses sink fd 5 and jailed spill directories, and takes sink-fd ownership
only after the fd API is admitted.

`strategy_report_sink_summary_v1` is an additive query in
`<pineforge/report_sink.h>` for both sink transports. It avoids a record
read-back when a jailed child publishes its summary. The existing
`pf_report_sink_receipt_v1` remains exactly 144 bytes. The wire and report
sink ABI versions remain 1; the module stamp is `PF_ABI_VERSION` 10.
<!-- expectation corrected: 9 -> 10, because the order machine, native margin
notice and pending order mirror require a rebuild. -->

`pf_report_sink_summary_v1` is 72 bytes, aligned to 8 bytes, with these
offsets on both LP64 and ILP32:

| Field | Type | Offset |
| --- | --- | --- |
| `struct_size` | `uint32_t` | 0 |
| `version` | `uint32_t` | 4 |
| `count_t` | `int64_t` | 8 |
| `wins` | `int64_t` | 16 |
| `losses` | `int64_t` | 24 |
| `best_trade` | `double` | 32 |
| `worst_trade` | `double` | 40 |
| `max_drawdown` | `double` | 48 |
| `nonfinite_t_field` | `int32_t` | 56 |
| `complete` | `uint32_t` | 60 |
| `open_count` | `int64_t` | 64 |

In 2.0.0, the summary grew from 64 to 72 bytes with the new `open_count` field. A caller that passes `struct_size = 64` gets only the first 64 bytes.

Set `version = 1` and `struct_size` to the size of the caller's summary
(64 or 72 bytes). The query preserves `struct_size`, writes exactly that
many bytes and returns 0. For a NULL output, a bad handle or any other
size or version, it returns -1 and leaves the output unchanged. With no sink or
before successful report capture, values are zero and `complete` is 0.
New runs and sink replacement/removal reset the summary. Queries do no
I/O, never capture a report and never advance state.

After capture, require `complete == 1` in both receipts and require
`count_t` to equal the trailer's T count and the report's `total_trades`.
The summary folds the original T P&Ls in report order. Wins and losses
use strict positive/negative comparisons on closed trades. Best and worst
start at the first closed P&L and keep the earlier value on ties, preserving
the first zero's sign. With `complete == 1` and `count_t == open_count`,
both extrema are NaN. A single break-even close gives zero for both.
Cumulative P&L, its running peak and drawdown
start at +0.0; each row adds its P&L, updates the peak, then takes the
minimum of prior drawdown and cumulative minus peak. This nonpositive
trade-sequence drawdown is independent of the equity metrics.

`nonfinite_t_field` keeps its offset for layout compatibility and is
always 0. A trade value that is not finite is written as `null` in its T
row, and the run goes on. The fold uses the original doubles, so wins and
losses still count the sign of such a P&L. A best, worst or drawdown that
is not finite is NaN in the summary; consumers show it as absent and
publish the summary. Trailer completion attests stream
completion.

## What's *not* guaranteed

The following are **internal** and may change in any release without
notice:

- The C++ headers generated strategies compile against (`<pineforge/engine.hpp>`,
  `<pineforge/ta.hpp>`, the Pine source layer); the native host headers carry
  the separate source-compatibility promise of the [public contract](public-contract.md).
- The contract between codegen-emitted strategy code and the runtime's
  internal C++ types (TA classes, math, series, strategy commands).
- Internal symbol names (anything not tagged `PF_API`).
- The shape of internal log lines (use them for humans, not parsers).

Rebuild generated and native C++ objects against matching engine headers and
runtime. An earlier step advanced `BacktestEngine`, `NativeStrategyHost`, and the
private consumer to `engine_script_run_v17`; the higher-timeframe update advanced the same three to <!-- verified HEAD -->
`engine_script_run_v18` for the native higher-timeframe host surface <!-- verified HEAD -->
(`on_native_timeframe_bar`, `native_series_bar`), joined by the margin
surface (`native_liquidation_price` and two hooks that 2.0.0 removed), the
calculation-timing surface
(`on_native_recalculate`, `on_native_sub_bar`, `current_partial_bar`), the
anchored-leg hook (`resolve_anchored_level` over
`NativeAnchoredLevelView`) and the generic host hash extension
(`BacktestEngine::hash_host_extension`, with `BrokerStateHashSink` a
complete public type and `hash_source_extension` kept as the deprecated
spelling the default forwards to). That extension landed inside v18 rather than opening an
epoch, and moved no fingerprint: a host that overrides nothing folds the same
`"source:none"` marker, and the source host folds the same bytes through the
generic hook. The v19 value epoch advances the same three to
`engine_script_run_v19`; the host capability macro is <!-- verified HEAD -->
`PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V19`. Its frozen predecessor is
`host-fc7aad6`, the last epoch-18 `main` commit, and
`relocation-manifest-v18-v19.json` beside it records that transition: no host
virtual was added or removed, the request values moved from `native_order_v6` <!-- verified HEAD -->
to the previous `native_order_v7` inside the epoch, and later work changed <!-- verified HEAD -->
layouts inside v19. The source compatibility
order type is gone; the source extension hashes adapter and scheduler state instead
(under `pineforge-source-adapter/v3`, advanced to v4). <!-- verified HEAD -->
Native request/core/event values are `native_order_v9`, the private
consumer identity is
`native-consumer/v14`, driver types are `native_driver_v5`, and run specs are
`native_run_spec_v4` (the higher-timeframe update adds `NativeRunSpec::subscriptions`, folded into
the continuation hash only when it is non-empty; the margin update adds
`NativeRunSpec::margin`, folded only when it is set; the calculation update adds `calculation`,
`max_recalculations_per_point` and `open_bar_view`, folded only once the
trigger or the open-bar view is non-default). The margin update also adds
`RequestDefinition::origin` and the `MarginCallEvent` alternative to the
request values; `RequestOrigin::Host` — every host request — folds nothing,
so no established continuation hash moves.

The 1.11.0 step from v19 to v20 is an epoch move for a layout change:
`CacheDefaults` gained `ledger_cache_max_bytes` and the cache policy classes
(`include/pineforge/cache_policy.hpp`), and `PF_STREAM_ENGINE_LAYOUT_VERSION`
moved from 3 to 4. It advanced the engine, host and
consumer to `engine_script_run_v20` and the host capability macro to <!-- verified HEAD -->
`PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V20`; the domain tags and the state-hash
recipes kept their names. A C++ object built against 1.10.x headers must be
rebuilt. `tests/test_ledger_cache_epoch_layout.cpp` fails the build when the
layout of `CacheDefaults` changes under an unchanged epoch.

The 2.0.0 step from v20 to v23 also follows a layout change. Since 1.16.0
(layout stamp 20), `Trade` gained `exit_intent`, `entry_commission`,
`exit_commission`, `cumulative_pnl` and `closes_before_entry`. `PyramidEntry`
gained `entry_commission_paid`, `entry_commission_count`, `entry_commission_booked`, `entry_commission_size`, `uncounted` and `closes_before_entry`. The engine, host and
consumer move to `engine_script_run_v23` and the host capability macro to
`PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V23`; `..._V20` stays defined beside it. Rebuild every C++ object that
includes an engine header against the 2.0.0 headers and library.
`test_engine_epoch_reject` declares the same member in both
epochs, each with the class of its time. It requires the live caller to link and the linker to reject the
previous caller on its `BacktestEngine::broker_state_hash` symbol. It
needs no frozen headers or receipts and runs neither caller.

2.0.0 also removes the public C++ names that belonged to the Pine adapter's
unfilled order tables. The changelog lists them. A native host that uses one
of them must stop using it before it compiles against the 2.0.0 headers. The
adapter state hash changes with them, so stored broker and extension hashes
from 1.x do not match.

2.0.0 renames the setting for the size of a margin call, because it now
always counts. `NativeMarginModel::shortfall_multiple` and the C field
`margin_shortfall_multiple` are both called `margin_call_multiple` now. In 1.16.0 the
multiple counted only with `sizing` set to `ShortfallMultiple`; `sizing` and
its C field `margin_sizing` are gone. A program written for 1.16.0 does not
compile under the old name. What to write instead:

| In 1.16.0 | In 2.0.0 |
| --- | --- |
| `sizing` = `ShortfallMultiple` and `shortfall_multiple = 4.0` | `margin_call_multiple = 4.0` |
| `sizing` = `RestoreMinimum`, the default, with any `shortfall_multiple` | `margin_call_multiple = 1.0`, the C++ default; C always sets it |
| `sizing` = `Flatten` | a large multiple such as `margin_call_multiple = 1.0e9`: a call then sells everything that is held, as soon as the shortage is a billionth of it |

In 1.14.0, `PF_STREAM_ENGINE_LAYOUT_VERSION` moved from 4 to 5. Before
creating a strategy, the 1.14.0 `pineforge-live` rejects a module that
declares stamp 4. Rebuild such modules against the matching 1.14.0 headers.
Versions 1.12.0 and 1.13.0 each changed the internal layout but kept stamp 4,
so a 1.12.x runner did not catch the layout mismatch when loading a 1.11.x
module, nor a 1.13.x runner when loading a 1.11.x or 1.12.x module. Use
matching headers and runtime for those releases too. The C ABI was 5 in
1.11.0 through 1.14.0.

After 1.14.0, the live layout stamp advances from 5 to 6 because the consumer
stores each strategy's series-length TA lookback setting. Rebuild modules that
declare an older nonzero stamp with the matching engine headers. This
layout change did not raise the public C ABI.

The stamp then advances from 6 to 7 because `NativeRunSpec` adds
`limit_fill_penetration_ticks` and `Limit` adds `ignore_penetration`, and from
7 to 8 because `RejectedEvent`, `ReplaceRejectedEvent` and `CancelledEvent`
carry the decision bar index and time. Modules declaring an older nonzero
stamp must be rebuilt against the matching engine headers. The public C ABI
rises to 6 in 1.15.0, when `pf_native_run_spec_v1` gains the same field (#1161).

Recompile C++ objects that embed a series-length TA adapter or
`ta::PercentileWindow` as well: the adapters now store the captured cap, and
the percentile window uses size-based indices. Regenerate and relink strategy
modules with the paired engine and code generator. The series-length SMA also
stores its running sum, before and after the current bar.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 11 for the price bands in #1189. On
Linux x86_64 with GNU libstdc++, `SymInfo::tick_table` holds the 24-byte
vectors `thresholds` and `ticks`. This adds 48 bytes to
`PineExecutionAdapter` (90760 to 90808) through `staged_.syminfo`.
`PineStrategyHost` grows by 96 bytes (109840 to 109936): 48 in `adapter_`
and 48 in its `BacktestEngine` base's `syminfo_`. The 4-byte
`PineStrategyConfig::backtest_fill_limits_assumption` fits in former
padding in each `config_` and contributes no growth.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 12 for the limit penetration policy in
#1220 and the per-window intraday grids in #1221. `WorkingRequestCore`'s
nested `InstanceBinding` gains two `LimitPenetrationPolicy` members, and
`FixedGridLeads` gains `window_grid`. The stamp rises for these declarations
although no measured size or offset moves: the pins for 12 differ from those
for 11 only in their stamp row.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 13 for exact waypoint execution in
#1223. `NativeRunSpec` gains `exact_waypoint_execution`, so the consumer's
`state_` grows from 1200 to 1208 bytes and `NativeExecutionConsumer` from
11856 to 11864; `running_spec_`, `consumed_high_water_`, `rows_current_` and
the three `selected_epoch_` members move by 8 bytes. No `BacktestEngine`
size or offset moves.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 14 for the extreme-window option in
#1224. `ta::Highest` and `ta::Lowest` take an `ExtremeWindow` option, which
changes their declarations. The stamp rises for these declarations although
no measured size or offset moves: the pins for 14 differ from those for 13
only in their stamp row.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 15 for the distribution sample the
intraday loss walk records at each bar point in #1262. `NativeCoordinate`
gains `distribution_point`, which changes its declaration. The stamp rises
for this declaration although no measured size or offset moves: the pins
for 15 differ from those for 14 only in their stamp row.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 15 for the second auxiliary feed in
#1339. `BacktestEngine` gains the virtual `set_aux_security_finer_feed`,
declared beside `set_aux_security_feed`, so its virtual table changes and
the slots after it move. The stamp rises for this declaration although no
measured size or offset moves: the pins for 15 differ from those for 14 only
in their stamp row.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 16 where the two 15 raises merge (#1339
and #1262). No measured size or offset moves beyond those each paragraph
above names.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 17 for the first-window tie rule in
#1329. `ta::ExtremeRing`, the bar ring behind `ta::Highest`, `ta::Lowest`,
`ta::HighestBars` and `ta::LowestBars`, keeps the first bar of the current run
of calls, which changes its declaration. The stamp rises for this declaration
although no measured size or offset moves: the pins for 17 differ from those
for 16 only in their stamp row.

`PF_STREAM_ENGINE_LAYOUT_VERSION` is 18 for the multi-window weekday mask in
#1391. `native_calendar::SessionDay` keeps the nominal date of a session day
under such a mask, and `native_calendar::SessionDayMemo::State`, whose day
slots hold a `SessionDay`, changes with it. The stamp rises for these
declarations although no measured size or offset moves: the pins for 18
differ from those for 17 only in their stamp row.

Stream layout 25 also stores `session_kind` in `SymInfo` and `NativeRunSpec`.
No release has this layout; 1.16.0 has 20. The C structures
and setter signatures are unchanged.
2.0.0 uses ABI 10 and stream layout 37, which keeps in `NativeExecutionConsumer` the rows that a joined chart reads where other rows lie outside the hours. In layout 36 `NativeStrategyHost` is made of a `StrategyHandle` and nine parts with fields of their own and has no class below it. Layout 35 takes unused members out of `BacktestEngine` and `NativeExecutionConsumer` and adds `margin_call_covers_cost` to `NativeMarginModel`. Layout 34 keeps up to 1,024 values of a series or of an indicator's window in one block of memory and stores in `NativeExecutionConsumer` how far a run has come on its calendar. Layout 33 added the regular and extended hours of a symbol to `SymInfo` and `NativeRunSpec` and put the bounds on a program's own lists behind one pointer of `NativeExecutionConsumer`. It also holds the `BacktestEngine` virtual `set_chart_bars`, which moves no measured size or offset. Layout 27 came with the order machine and native margin call notice. The preceding layout 26 added the `BacktestEngine` virtual `set_host_symbol_string`, changing its virtual table without moving any measured size or offset. Both `BacktestEngine::run` overloads with timeframes take the bar magnifier switch as `int`, and `NativeBeginArgs` ends with `bar_magnifier_not_given`; `PINEFORGE_HAS_BAR_MAGNIFIER_NOT_GIVEN_V1` announces that a negative number means "not given".

Stream layout 39 comes behind 2.0.2; no release has 38. The engine also keeps whether somebody has set `session_kind`:
the chart's bars tell whether it has early and late trading only where nobody did.
`bar_magnifier_enabled_` moves by one byte. No size and no other measured offset moves, and the C
structures and setter signatures are unchanged. Rebuild native hosts and the live runner's modules
against the headers of the version that runs them.

Stream layout 40 follows it, and no release has 39 alone. `NativeExecutionConsumer` also keeps the live
row that waits for what trades behind its close (@ref mtf), and behind which closes such rows have
come. It is 72 bytes larger, and no measured offset moves.

Stream layout 26 also introduced the unfilled order cap.
`NativeRunSpec` gains `max_unfilled_orders`, a 64-bit word after
`exact_waypoint_execution`, so the consumer's `state_` grows from 1320 to 1328
bytes and `NativeExecutionConsumer` from 12080 to 12088; `running_spec_`,
`consumed_high_water_`, `rows_current_` and the three `selected_epoch_`
members move by 8 bytes. No `BacktestEngine` size or offset moves. The field
belongs to `native_run_spec_v4` and folds into the spec digest only when it is
not the default 100000, so a spec that leaves it keeps its digest. The C
surface grows additively: `pf_native_run_spec_ext_v1` gains a seventh layout,
the `max_unfilled_orders` tail read under `PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS`,
and `PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE` names the sixth. A C caller
built before the tail keeps the default cap. Rebuild native hosts and the live
runner against the 2.0.0 headers.

`NativeRunSpec` also gains `quiet_interval_bars`, a `bool` right behind
`exact_waypoint_execution`; no size or offset moves with it. It folds into the
spec digest only when it is `false`. In C it is a `uint32_t` word of the same
seventh layout, behind `max_unfilled_orders`,
read under `PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS`. A C caller built before the
tail keeps the default: a quiet interval of a run fed by prints is a bar.

`NativeRunSpec` gains `report_every_look` and `report_entry_fee_when_paid`, two
`bool`s right behind `report_open_position_at_end`; no size or offset moves with
them. Each folds into the spec digest only when it is `true`, and never under
`KernelRecordedAtHostMarks`. In C they are bits of `report_options`, the word
behind `quiet_interval_bars` in the seventh layout, read under
`PF_NATIVE_SPEC_EXT_REPORT_OPTIONS`. A C caller built before the tail keeps both
off. `pf_native_report_policy_e` gains
its third value, `PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS`, and
`strategy_native_mark_report_point_v1` marks a point under it.

`NativeRunSpec` gains `account_fx_at_bar_open` too, a `bool` right behind
`quiet_interval_bars`; no size or offset moves with it. It folds into the spec
digest only when it is `true`, and into the continuation of a run with an FX
curve only when it is `false`. In C it is the word behind `report_options` in the
seventh layout, read under
`PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN`. A C caller built
before the tail keeps the default: each price takes the rate of its own moment.

`NativeRunSpec` gains `allow_zero_capital`, a `bool` right behind
`account_fx_at_bar_open`; no size or offset moves with it. It is in no digest:
the capital itself is. In C it is the bit `PF_NATIVE_SPEC_OPTIONAL_ZERO_CAPITAL`
of the base spec's `optional_mask`, so no C layout changes. Without it an
`initial_capital` of 0 is refused, as in 1.16.0.

`NativeRunSpec` gains `ten_digit_money`, a `bool` right behind
`allow_zero_capital`; no size or offset moves with it. It folds into the spec
digest and the continuation hash only when it is `true`.
In C it is the word of the seventh layout behind `account_fx_at_bar_open`,
read under `PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY`. A C caller built before the tail
keeps the default: no money is rounded, as in 1.16.0, and a size reads as the
`double` next to its decimal. `metrics::compute_trade_stats` and
`metrics::TradeStatsAccumulator` take an `order_action::Arithmetic` as a new last
argument. Without it the net profit is one sum of all rows, as in 1.16.0.

`NativeRunSpec` gains `walk_still_sub_bars`, a `bool` right behind
`ten_digit_money`; no size or offset moves with it. It folds into the spec
digest and the continuation hash only when it is `true`. In C it is the bit
`PF_NATIVE_SPEC_OPTIONAL_WALK_STILL_SUB_BARS` of `optional_mask`. Without it a
smaller bar that traded nothing at one price is one point, as in 1.16.0.

`NativeRunSpec` gains `order_rules`, a `NativeOrderRules`, right behind
`walk_still_sub_bars`. The members behind it move. It holds one `bool` for each rule,
all off by default. Each folds into the spec digest and the continuation hash only
when it is on; for `free_side_shut` one side alone must have a margin as well. In C it
is the last word of the seventh layout, behind
`margin_call_covers_cost`, with one `pf_native_order_rule_e` bit for each rule, read
under `PF_NATIVE_SPEC_EXT_ORDER_RULES`. A C caller built before the tail keeps every
rule off.

`NativeRunSpec` gains `series_on_chart_grid`, a `bool` right behind
`order_rules`, and `calculate_unfinished_period`, a `bool` right behind
`report_entry_fee_when_paid`. The first folds into the spec digest only when it is
`true`. The second is in no spec digest: the continuation
hash tells of it in a batch whose bars end inside a chart period. In C they are
the bits `PF_NATIVE_SPEC_OPTIONAL_SERIES_ON_CHART_GRID` and
`PF_NATIVE_SPEC_OPTIONAL_CALCULATE_UNFINISHED_PERIOD` of `optional_mask`. Without
the first the trading hours end the bar of a declared series that they cut, as in
1.16.0; without the second a program sees whole periods only, as in 1.16.0.

`NativeRunSpec` gains `series_wait_for_close`, a `bool` right behind
`series_on_chart_grid`; no size or offset moves with it. It folds into the spec
digest and the continuation hash only when it is `true`, and never under
`KernelRecordedAtHostMarks`. In C it is the bit
`PF_NATIVE_SPEC_OPTIONAL_SERIES_WAIT_FOR_CLOSE` of `optional_mask`. Without it the
instrument's type says whether a bar of a declared series that a short day leaves
open waits for the next session, as in 1.16.0.

`NativeRunSpec` gains the `bool` `restart_periods_each_year` too, and
`native_calendar::SessionCalendar` one of its own. Both lie in former padding: no
size and no offset moves. The spec digest folds the field only when it is `true`.
`SelectedPlanRequest` and `SelectedRetainedRequest` have it behind
`feed_tolerant`, in former padding too.

`NativeRunSpec` gains `closing_prints`, a `bool` right behind
`restart_periods_each_year`; no size or offset moves with it. It folds into the spec
digest and the continuation hash only when it is `true`. In C it is the bit
`PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS` of `optional_mask`. Without it a live run
refuses a bar stamped at the close itself that belongs to the chart's bar before it,
and names the setting. 1.16.0 refused it under `Canonical` labels, as a gap, and took
it under `FeedTolerant` ones.

Behind 2.0.2 `NativeRunSpec` gains `prints_at_breaks`, a `bool` right behind
`closing_prints`; no size or offset moves with it. It folds into the spec digest and
the continuation hash only when it is `true`. In C it is the bit
`PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS` of `optional_mask`. Earlier engines refuse
a spec with this bit.

`exact_waypoint_execution`, which only C++ could set in 1.16.0, has a bit in C as
well: `PF_NATIVE_SPEC_OPTIONAL_EXACT_WAYPOINT_EXECUTION` of `optional_mask`.

`NativeMarginModel` gains `margin_call_covers_cost`, a `bool` behind
`margin_call_multiple`. `liquidation_label` and `liquidation_comment` stay the
last two members, and in C the last two fields of the third layout, as in 1.16.0.
The switch folds into the spec digest only when it is `false`. In C it is the word
of the seventh layout behind `ten_digit_money`,
read under `PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST`. A C caller built before
the tail keeps the default: a margin call also covers its own fee and slippage.

`pf_native_margin_call_v1` gains `number`, `bar_time_ms` and `ticket` behind the
fields of 1.16.0. A C caller built before them sends the old size and gets the
old fields.

In 2.0.0 the values of `<pineforge/native_order.hpp>` live in the namespace
`native_order_v9`. The host's move to
`engine_script_run_v23` makes the linker refuse a native host built
against earlier headers. Rebuild code that uses the order values alone, too.

| Matrix role | Internal identity |
| --- | --- |
| Live engine/host library | `engine_script_run_v23` |
| `host-e7cdf05` immutable provider | `engine_script_run_v15` | <!-- verified HEAD -->
| `host-ab9714b` immutable provider | `engine_script_run_v16` | <!-- verified HEAD -->
| `host-fc7aad6` immutable provider | `engine_script_run_v18` | <!-- verified HEAD -->
| Source extension | `pineforge-source-adapter/v6` |

The verifier prepares seven immutable historical archives with the profile's
compiler/settings and authenticates every receipt against the real archive and
header bytes. The active transition control is deliberately narrower and
executable: callers compiled against `host-fc7aad6` v18 link to its archive,
callers compiled against live v23 link to the live archive, and both v18→v23
and v23→v18 links must reject the exact epoch-qualified
`broker_state_hash` symbol of the strategy's class, `BacktestEngine` in v18 and
`NativeStrategyHost` in v23. Settlement, script-host, and
aggregate controls each exercise that pair; no caller executable is run. The
`host-ab9714b` v16 archive stays the runtime-budget baseline
(`scripts/check_runtime_budget.py`) and a historical input.

The v18 to v19 step, between development builds before v1.0.0, is an internal C++ epoch
transition rather than a public C ABI break: the historical `PF_ABI_VERSION` was 4 on both sides. <!-- verified HEAD -->
The 1.8.0 module rebuild requirement advances the C ABI independently.

`declare_native_bar_open_hook(bool)` lets the kernel skip an empty bar-open
callback. A host without its own version needs no declaration, and a C host makes it by leaving `on_bar_open` unset.
`declare_native_tick_hook(bool)` does the same for `on_native_tick`, in C by
leaving `on_tick` unset. No size or offset moves with it.
A C host without `on_precommit` takes the kernel's own fill admission.

The shared-library export change adds four `BacktestEngine` virtuals inside v19, beside
`set_aux_security_feed`: `set_symbol_feed`, `set_symbol_feed_column`,
`set_symbol_facts` and `set_recorded_series`, the source host's doors for
`strategy_set_symbol_feed` and its three siblings. Like
`hash_host_extension` inside v18, they land without an epoch; they change the
vtable, so a generated or native C++ object compiled against an earlier v19
header is rebuilt with the library (the subclass contract is internal, as
`engine.hpp` states). No value moves: the kernel's defaults answer false, and
a run with no symbol data folds nothing new. The C side is append-only -- four
functions, each behind its own `PINEFORGE_HAS_…_V1` probe -- so
`PF_ABI_VERSION` was still 4 when these functions were added. <!-- verified HEAD -->

Recorded outputs are part of the engine since 1.5.0.

Recorded outputs (`docs/outputs.md`) adds the recorder to
`BacktestEngine` inside v19, without an epoch: data members outside both
hashed regions and non-virtual members (`declare_outputs`, `output_run_begin`,
`output_bar`, `output_value`, `output_event`, `output_constant` and the
readers behind the C functions); no virtual is added. The layout grows, so a
generated or native C++ object compiled against an earlier v19 header is
rebuilt with the library, as for XSYM-D's virtuals; the script and settlement
ABI matrices accept it unchanged. No value moves: recording is off until a
caller enables it, and nothing a run computes reads the record. The C side is
append-only -- group `pf_outputs`, behind `PINEFORGE_HAS_OUTPUTS_V1`: nine
runtime functions and three a recording module defines. In 1.5.0, `PF_ABI_VERSION` was 4, <!-- verified HEAD -->
and `pf_report_t` did not grow.

Two public surfaces named for the reference platform were given a generic primary
spelling without an epoch, because an alias needs none, and the old spellings
were removed for 1.0 without one, because removing an alias moves
nothing. The C fields are `pf_equity_stats_t::sharpe_monthly` /
`sortino_monthly` (pre-1.0 also `sharpe_tv` / `sortino_tv`):
`sizeof(pf_equity_stats_t)` (120), the field offsets (48, 56) and
`offsetof(pf_metrics_t, equity)` (648) are unchanged, and `static_assert`s in
`src/c_abi.cpp` pin them. The other surface, the enumerators
`Domain::FillRecalc` / `MagnifierFillRecalc` (pre-1.0 also `Coof` /
`MagnifierCoof`) of `pineforge::exit_legs::lifecycle_v1`, has been removed since
with its header. `test_removed_public_spellings` holds that each old spelling of
the C fields fails to compile. Serialized report keys are unaffected: a report
dictionary still carries `sharpe_tv` / `sortino_tv`
(`scripts/test_report_schema_keys.py`). With the anonymous union gone, the
public C headers are plain C99, which `test_native_c_api_c99` compiles at
`-std=c99 -pedantic-errors`. Rulings of record: ADR-0001, "Deprecated public
spellings".

The two relocation manifests remain reviewed descriptions of the v16→v18 source
and host transition and of the v18→v19 one; neither is proof by itself. The proof is the authenticated
archive/header input plus the acceptance/rejection links above. The frozen
pending-row POD is checked separately. Preparation never overwrites an
existing provider directory or substitutes a symbol stub for a real archive.

The values of a cancellation (`pineforge::order_cancellation_v1`), of an
exit's legs (`pineforge::exit_legs::lifecycle_v1`) and of a growing reservation
(`reservation_expansion_v1`) have been removed with their
headers, and so have the admission values and their journal,
`pineforge::admission`. Of an order's birth only `OrderBirthCause` is left, in
`<pineforge/order_birth.hpp>`.
Authenticated unshipped pre-version headers are draft-only negative controls,
not definitions that existed in shipped cc0. Inline accessors always require
matching headers. Standalone
versions are independent of the containing engine epoch; no financial draft is
part of this aggregate ABI.

`PINEFORGE_HAS_SCRIPT_RUN_PREPARE_V1` remains 1: it describes the existing hook
capability, not the class layout version. Regenerate and rebuild a strategy
module to obtain complete script-state reset; replacing an archive does not
retrofit an old module. Public C function signatures and
`strategy_stream_api_version()` (1) are unchanged; `PF_ABI_VERSION` rose to 5
for the 1.8.0 module rebuild requirement. The pending-order v1
mirror preserves all 406 pre-change field names/types/offsets and its full
3192-byte size. No field is added for these placement derivations: the original
admission operands already have actual-value projections, while removed native
booleans survive as derived legacy outputs. Compiler static assertions compare
every field with the authenticated v9 mirror. Size-limited reads keep old callers
within their buffers.

Namespace versioning protects referenced internal C++ symbols; it does not
validate an erased `pf_strategy_t` handle. Use a handle only with functions from
its creating strategy module. A fully self-contained old module can still use
its own matching runtime; this check does not turn it into a module of the current epoch.

The current integrated representation uses generic broker fingerprint domain
`pineforge-broker-state/v22` and stream fingerprint version 20; the source
extension begins with `pineforge-source-adapter/v6`. Native consumer identity
is `native-consumer/v14`, driver values own `native_driver_v5`, and run specs own
`native_run_spec_v4`. Consumer v13 keeps no cursors any more for the bars and
calculations that it makes for intervals without prints: such bars now follow from the
last accepted input. The timezone-content identity change
bumped the consumer identity v7 -> v8: the
continuation digest's *recipe* changed, because the timezone identity entered
it as `TimezoneIdentityDescriptor::resource_digest` — an FNV-1a over the zone
files the resolver read — in place of `zoneinfo_root` and `resource_paths`, which
named this machine rather than the run. The v19 value epoch (the v19 live-state hash change)
bumps it v8 -> v9 and moves every continuation, broker-state, stream and
recorded per-bar value once, while no trade moves: the continuation folds the
consumer's live state only, word by word (one multiply-xorshift per 64-bit
word), and no longer the command history, the driver log or the account log;
it folds the order core's two counters and running digests of its group-effect
receipts, its cohort receipts and a compact record (kind and reason) of every
committed event; and the former broker fingerprint `pineforge-broker-state/v19` folded <!-- verified HEAD -->
the closed rows as their count and a running digest, each row once it is final,
instead of every row at every read. A row is final once the applied
notification of the execution that booked it has returned; a host that changes
a final row names the first one through
`NativeStrategyHost::native_closed_rows_amended`, a C++-only member of the v19
host (a C host never writes a closed row). The latched continuation is taken
at once again: the deferred continuation capture's deferred view saved the v18 log folds, which
v19 no longer makes, and no value moves with it. `native_run_spec_digest`
keeps its byte-wise FNV-1a and its values. The values the tree pins were
re-pinned once, each marked "expectation corrected".
Exact waypoint execution (#1223) bumps the consumer identity v9 -> v10:
`NativeRunSpec` gains `exact_waypoint_execution`, and the pinned continuation
and broker-state digests move once more, while no trade moves.

Broker v20 folds the new continuation and host extension and drops two
net profit roundoff values. Stream 20 folds that broker hash. Consumer v11
includes fill priority, quantity remainders and
position margin. Adapter v5 includes the order book and its projections,
claims and reservations, loss limits by unit, session dates and intrabar
array requests. It drops two receipt counters that were always zero.
Values from before this change are not comparable with the new hashes.

Broker v22, consumer v14, adapter v6, version 5 of the scheduler, version 5
of the order link, version 9 of the request sites and version 3 of the request
callers move every continuation,
broker-state, stream and recorded value once more, while no trade moves. They
leave out what no decision reads: words that were always the same, second copies,
the ten input bars that a stream kept, the numbers that requests had on bars gone
by, stores that a run left empty, old switches,
and a limit rule that the driver held for scripts and never asked. Each order rule
that is on, a session kind that is given and money in ten digits add their own word.
The scheduler takes each number of the bars that a run has used as one word,
not byte by byte.
`native_run_spec_digest` moves only for a spec with `ten_digit_money`, which
1.16.0 did not have.

The journal window originally moved the request values to
the previous `native_order_v7`: the order core's command journal is a window with <!-- verified HEAD -->
absolute positions, `RequestDefinition::root` and the core's chain index
replace the journal scan the cohort commands made, and a trail's arm ordinal
is its tracking state's. `NativeRunSpec::event_retention` joins
the other settings in `native_run_spec_v4`. The digest includes it only when it is not the
default `Window`, so a spec that leaves it keeps its digest. The C surface
grew additively under the previous `PF_ABI_VERSION` 4 — `strategy_native_acknowledge_events_v1`, <!-- verified HEAD -->
`strategy_native_event_window_v1` and a fifth `pf_native_run_spec_ext_v1`
layout — and a C caller that does not send the retention word keeps `FULL`,
so a caller built before the tail reads back the record it always did. The
continuation folds the state the window made durable (the chain index, a
trail's arm ordinal, the FX-roll check's two chart opening times); the values
that moved with it were re-pinned once more, each marked.
The retired-row compaction advances the source extension v3 -> v4, and the scheduler's
sub-domain inside it `pineforge-pine-scheduler/v2` -> v3, and moves every Pine <!-- verified HEAD -->
broker-state, recorded per-bar and host-extension value once, while no trade,
equity point, event or readback moves: a read of the extension costs what is
live, not what the run has placed. The adapter erases the placement row of a
request that no longer works once no reader can reach it (at each bar open,
after the terminal receipts are observed), and folds the rows it retains in
incarnation order beside the table's high water, its erased-row count and a
running digest of the erased rows' identities. The logs no decision reads
back -- the dropped-close receipts, the calc-on-order-fills close bases, the
exit phases of final trades, the admission journal's events, a bracket
family's settled members, a cohort's origin roster -- and the scheduler's
consumed input prefix fold as counts and running digests, each element once;
the auxiliary request.security feed folds as the digest taken when it is set.
The values the tree pins were re-pinned once more, each marked "expectation
corrected ... because v19-E folds live adapter state".
The cancelled-origin retirement moves every Pine broker-state, recorded per-bar,
host-extension and continuation value once more, inside the v19 epoch before
its first release and with the source extension still v4, because two of those reads
still cost what the run had done. An exit the script cancelled and re-placed
every bar at one level kept its lifecycle for a revival that never reads a
cancelled exit, one row per bar the whole position cycle long: a strategy.cancel
or strategy.cancel_all now retires every leg of each exit it withdraws, live
or dormant, and the adapter lets such a row go. And every opening stayed on
its id's kernel cohort roster, which the continuation folds member by member:
an origin whose request chain no longer works and that holds no open lot now
leaves the roster at the next bar open. The dead
`PineExecutionAdapter::path_order_` leaves the extension's fold with them (the
leg order a run declares folds in the spec digest, `NativeRunSpec::path_order`).
Trades move only where a margin call used to revive an exit the script had
cancelled while it was live, or while the adapter had it parked for a
margin-call slice; the values the tree pins were re-pinned once more.
The adapter state consolidation moves them once more, inside the v19 epoch before its first release and with
the source extension still v4, in one hash step. The Pine host no longer owns
lot excursions: it keeps the kernel's `owns_lot_excursions()` default, so the
extension's fold no longer carries the retired host model's state (its
excursion caches and level fills), and every value that folds the extension
moves. A default `strategy.exit(from_entry)` under FIFO now reserves its
entry's own quantity, the oldest lots first, as TradingView's pyramiding tape
books it, so the witnesses whose seeded storms exercise it move their trades
too. The corpus moves only where the excursion cells moved toward TradingView
(19 probes); the values the tree pins were re-pinned once more, each marked
"expectation corrected (H-THIN, ...)" with the value's cause.
Stable `RunIdentity` / `RequestHandle` / `Birth` remain
`native_order_v1`; request, core, and event values use `native_order_v9`.
The 1.8.0 value epoch advances from the previous `native_order_v7` to `native_order_v8` <!-- verified HEAD -->
because those layouts changed between 1.6.x and 1.7.0 inside v7, and 1.7.0
shipped without an epoch move; the new namespace separates every earlier native
module, 1.7.0 ones included, from this release. Rebuild
native C++ modules against the matching headers and archive; stale v7 order
symbols are refused at link or load time. `PF_ABI_VERSION` advances from 4
to 5 because the adapter and engine headers grew members and the C export
`strategy_initial_capital` was added since 1.7.0, so the loader also refuses a
strategy library stamped 4 with its ABI mismatch diagnostic before calling any
strategy entry point.
Terms receipts, attempted terms, deferred
remaining units, and a staged FX-curve digest contribute through the
native continuation hash. Lifecycle definitions, generations, obligations and
replay receipts, plus causal journal state remain represented. Existing
reservation, Pine instruction, activation, quantity, predecessor and birth facts
remain represented. Selected cohorts, their executed live scopes, current
callback quote/cutoff facts and queued notification order contribute to native
continuation identity.
The Pine component schema remains 1; it is
independent of the aggregate fingerprint version. Fingerprints from earlier epochs are
not comparable. Fingerprints are replay checks, not serialized checkpoints or
complete hashes of private strategy state. The native runner already binds
its strategy-library SHA; its ledger format and Python provenance fingerprints
are separate contracts and do not change here.

Determinism is conditional on identical externally supplied market, intent and
fill-report sequences, configuration, code and version. It is not a claim that
live execution prices, quantities or callback arrival are predictable. The
epoch change itself changes linkage and fingerprint identity. The accompanying
native execution behavior is described in [Native engine](native-engine.md);
the ABI boundary alone is not a claim that every execution path is unchanged.

If you find yourself reaching for any of these from outside the PineForge
transpiler (`pineforge-codegen`), you're holding it wrong — file an issue and we'll
lift the missing surface into the public ABI.

## The header that reads a result file

`<pineforge/result_file.h>` has no `PF_API` declaration. The whole reader is in the header, as `static inline`
functions for C99 and C++17: a program that uses it needs no library, and none of its structs crosses the border of a
strategy module. A newer reader is taken by compiling the program again.

[The file](@ref result_file) has versions of its own, one for each kind of block. A reader passes over kinds that it
doesn't know and refuses a later version of a kind that it knows. So an older program either reads the file of a newer
engine or says that it can't; it never takes a value for something else.

## Version macros

The generated `<pineforge/version.h>` exposes, for v1.0.0 as its release
tarballs ship it and a build at its tag writes it:

```c
#define PINEFORGE_VERSION_MAJOR  1
#define PINEFORGE_VERSION_MINOR  0
#define PINEFORGE_VERSION_PATCH  0
#define PINEFORGE_VERSION_STRING "1.0.0"
#define PINEFORGE_VERSION_FULL   "1.0.0"   /* or "1.0.0-3-gabc1234-dirty" */
#define PINEFORGE_GIT_SHA        "5718c5d"
```

`PINEFORGE_VERSION_STRING` is MAJOR.MINOR.PATCH, as are CMake's
`project(VERSION)`, the package's `PineForge_VERSION` and #pf_version_get; a
release candidate's `-rc.N` lives in `PINEFORGE_VERSION_FULL`, the package's
`PineForge_VERSION_FULL` and #pf_version_string. The candidate v1.0.0-rc.1
reads the same but for its sha and `FULL`, `"1.0.0-rc.1"`. The trailing `-N-gSHA[-dirty]` is
`git describe`'s, for a git checkout past its tag; a tarball build, or one
configured with `-DPINEFORGE_VERSION_SOURCE=FILE`, carries the `VERSION` file
exactly. `scripts/test_cmake_version_source.py` (CTest
`test_cmake_version_source`) holds the resolution, from `VERSION` and from a
tag; the installed-package smoke test that `scripts/ci_verify.py` runs
(`cmake/smoke_consumer`) holds that the package, the installed header and the
linked library name one full version, and that it is `VERSION` exactly.

Use these for compile-time gating of features added in later minors:

```c
#if PINEFORGE_VERSION_MAJOR > 0 || \
   (PINEFORGE_VERSION_MAJOR == 0 && PINEFORGE_VERSION_MINOR >= 2)
    /* code that requires 0.2+ */
#endif
```

The runtime's actual linked version is also queryable at runtime via
#pf_version_get and #pf_version_string.
