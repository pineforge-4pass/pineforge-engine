# Standalone native engine refactor
A working record for the project's maintainers; the pages for users are in `docs/pages`.
Status at 2026-09-14: R4-A is complete; R4-B native execution terms are in
implementation. The table records acceptance status, not elapsed work or a
forecast. That snapshot predates the close of R4 (R4-B #251, slice C #254) and
the R5 audit waves, so read the table below as its record, not today's status.

The acceptance boundary is a standalone C++ backtest and forward-execution
state machine. Codegen and explicit adapters own PineScript policy. During
this refactor, unchanged compatibility results were acceptable; parity work
was to resume after the final native audit, and has landed again (#293–#298).

## Completed and remaining work

| Phase | Scope | Status |
| --- | --- | --- |
| R0–R3a | Native settlement, resting requests, scoped settlement and lifecycle prerequisites | Complete; retained as the native foundation |
| R3b | Shared settlement fill migration | Complete ([PR #247](https://github.com/pineforge-4pass/pineforge-engine/pull/247)) |
| R3 observation | Source-day observation isolation | Complete ([PR #248](https://github.com/pineforge-4pass/pineforge-engine/pull/248)) |
| R4-A | Selected closes, current-point execution, native run specification and forward lifecycle | Complete ([PR #250](https://github.com/pineforge-4pass/pineforge-engine/pull/250)) |
| R4-B | Host-sized terms, exact reversal, precommit view, immutable native FX curve, ABI fencing, example and docs | In implementation; no R4 acceptance claim |
| Slice B | Source-layer cut, including the generic native FX broker-open epoch clock | Intermediate ownership boundary landed; no R4 credit |
| Slice C | Pine compatibility adapter lowering onto the native seams | Compatibility deletion landing complete locally; pending the campaign-level integration gate |
| R5 | Final requirement and compatibility audit | Open |
| R6 | Resume the parity improvement campaign after the audit | Queued |

The campaign ledger still retains its historical sub-phases. A design document,
partial implementation, example, or test oracle never by itself marks a phase
accepted.

## Accepted scoped-settlement prerequisite

PR #244 completed **R2a scoped native settlement**, the internal prerequisite
for owner-bound closes. It was squash merged as
`e7d023dbdff1c98229155ec5bcdd1e4ac534f5fb`. Its tree
`0201bf052429490fb453bbfd6037e5afd1669626` is identical to the independently
reviewed and measured candidate `794d1f27bf46f23be238f8cdf9173d9a132d3b6b`.
The scope selects all surviving fragments of an opening request in its exact
position cycle, preserving siblings, historical entry costs and one current
execution fee. Existing whole-book settlement remains available.

- Fresh local Release build: 309/309 CTests. The scoped-close suite has
  12 numerical cases and 3319 checks; additive and existing ABI checks passed.
- Completed fixed-population cloud retry: 72/72 cases and 4190/4190 scored
  probes, with zero full-grade, raw-trade, substantive-verifier, coverage or
  configuration differences against accepted R1. The first 71/72 attempt
  failed during one cloud task's startup and was abandoned; attempt 2
  completed without a code change.
- All nine PR checks and four post-merge workflows passed. Independent
  final candidate review was GREEN.
- The actual gate execution returned
  **FAIL: `target.not-positive` only**, because results did not improve.
  This is retained as a FAIL under the authorized neutral-refactor exception.
  The campaign baseline remains unchanged; promotion was skipped.

These results apply to R2a. They do not establish acceptance of the later
resting-order implementation, and R2a is not an additional completed roadmap
phase.

## Accepted R2 resting-order state machine

PR #246 completed the native resting-order contract:

1. Limit, stop, stop-limit and trailing requests retain trigger state and
   partial remainders. Matching distinguishes actual tick prints from
   continuous modeled OHLC crossings, protects limit prices, and applies
   explicit request capacity at each original input point.
2. Owner-bound children use committed opening events and cycle identity.
   Typed group cancellation/reduction follows committed execution effects;
   replacement and exhaustion finish their dependency cleanup before a
   command returns. One opening request may own several physical fragments.
   Canceling its working remainder does not undo committed exposure.
3. PR #246's historical baseline used `native_order_v2` for request/core/event <!-- verified HEAD -->
   values; identity values remained `native_order_v1`. Engine, pending, host
   and consumer C++ boundaries were at epoch 13, with broker/stream hash version
   13. Existing native run-spec, calendar/driver value domains and C ABI 4
   prefixes remained.

The local Release suite and separate native acceptance checks pass. One
WebSocket transport test is skipped when the selected macOS libcurl lacks
WebSocket support. Native coverage exercises working-order quantities,
scoped ownership and costs, group effects, driver chronology, admission,
replay/reset, and failure prefixes. Independent review findings have
corresponding regression witnesses, including token ownership, event-sized
partial exits, exact deferred-receipt arithmetic and same-cursor execution prices.
The sanitizer ABI control also supplies the historical v12 destructor needed
for its RTTI; this changes only the link-test stub, not runtime behavior.

The final candidate `c57e8687d91027df09474b414369162e47b94bbb` passed independent
review, 326 local CTests (one macOS libcurl WebSocket skip), all nine PR checks
and four post-merge workflows. It was squash merged as
`e60e57156a54bb1c74c0c0a4f5a338fd924c046d`, with identical tree
`e209c89035ec884774f8f3e68e1dc118f26aaf51`.

The completed cloud comparison measured 72/72 cases and 4190/4190 probes with
zero grade, raw-trade, substantive-verifier, metadata, configuration or coverage
differences. The actual gate returned **FAIL: `target.not-positive` only**.
That neutral result is retained under the authorized refactor exception;
the baseline stayed unchanged and promotion was skipped.

R2 preserves all currently supported calendar, session, timezone, DST and
timeframe behavior. Source labels remain inert in the native kernel;
`from_entry`, source call grouping, Pine OCA policy and dormant revival belong
to codegen/adapters. Range-end reporting remains nonphysical.
The native R2 boundary is pinned; complete Pine lowering remains mandatory
R4 work. The parity-improvement campaign remains paused through the final
native audit.

## R4-D Slice C native-only source hierarchy

```text
Generated strategy / handwritten Pine fixture
  -> source::PineStrategyHost
       -> NativeStrategyHost
            -> BacktestEngine
Handwritten native host
  -> NativeStrategyHost
       -> BacktestEngine
```

The compatibility cut removed the legacy compatibility consumer, default legacy construction,
source pending-order book, source matching loop, lifecycle seams, and the
legacy scheduler/stream bodies after the preceding cut had switched every public Pine route.
`PineStrategyHost` owns a `PineExecutionAdapter` and `PineScheduler`; the
scheduler owns language state by value, and the adapter lowers each source
command into the generic native request state machine. `NativeExecutionConsumer`
is the sole execution authority. The C pending-order ABI remains v1, but its
read-only rows now come from `PendingIntentView`, not a compatibility order
object.

This records a local implementation boundary only. It is not a parity campaign
acceptance claim: the integration lead still performs the final composite
measurement and gate.

## R4-C epoch baseline (historical)

R4-C's L1 baseline used `native_order_v5`, engine/host <!-- verified HEAD -->
`engine_script_run_v17`, `native-consumer/v7`, broker/stream version 17, and <!-- verified HEAD -->
the source extension domain `pineforge-source-adapter/v2`; its native run-spec <!-- verified HEAD -->
was v2. Each of those has moved since: the tree now declares `native_order_v9`,
`engine_script_run_v23`, `native-consumer/v13`, `pineforge-broker-state/v21`,
`pineforge-source-adapter/v5` and `native_run_spec_v4`. Unchanged since R4-C:
identity values `native_order_v1`, the calendar `native_calendar_v2`, the
driver `native_driver_v5`, and the frozen ab9714b provider at v16 for the
runtime-budget baseline. `PF_ABI_VERSION` is now 10.
<!-- expectation corrected: 9 -> 10, because the order machine, native margin
notice and pending order mirror require a rebuild. -->

## Completed R3 settlement and observation milestones

PR #247 completed R3b shared settlement fill migration. It moved partial,
bound, percent, scratch, reversal, RAW and open/add fill paths onto
the shared native settlement owner while retaining historical paid costs, one
current execution ticket, physical residual quantities, and the established
source-policy boundaries.

PR #248 completed R3 source-day observation isolation. Native settlement and
financial counter checks are independent of source-day state; source
coordinators retain their preflight order and observe only committed rows.

These completed R3 milestones do not make an R4 acceptance claim. R4-B was then
in implementation as recorded above; it merged as PR #251.

## Deferred performance work

The performance wave stopped at the review cap and the release decision,
both in the campaign ledger. The items below were
measured or designed and then deferred, and none of them is
implemented. Each figure is the
named slice's own, on the host and with the tool given. A ratio is candidate
over base, so below 1 is faster, and "off / on" is the magnifier. Rulings are
quoted by their ledger title. Slice reports, scratch trees and prototype
branches are the maintainers' unpublished evidence; the column below names
them for the record only. "Linux aarch64" is the maintainers' Cortex-A725 host.

| Item | What it is | Measured size | Deferred by | Prototype and evidence | Reopens when |
| --- | --- | --- | --- | --- | --- |
| The quiet-bar protocol and one receipt read per bar | The prototype adds a per-bar bar-open request, a bulk fold of quiet driver points, the adapter's quiet-open predicate with lazy open bookkeeping, and a gate before the receipt poll. The optional-hook and quiet-point changes landed the hook declarations and the O(1) `has_command_after` (`src/native_execution_consumer.hpp:747`). The measured adapter gated the read in `observe_terminal_receipts`, which was removed with the old order path | Quiet-bar measurements, Linux aarch64 (Cortex-A725), callgrind and GBench: about ×0.88 on the 14 probes (an estimate from a measured −13 to −14 % floor bound for the bar-open request alone); after PB the receipt poll still costs about 250 instructions a bar on the no-order floor. On the profiled tree the quiet-bar probe asks the receipt gate 40,996 times and each once-per-bar-open gate 13,248 times: 3.09 reads a bar, 82 % of them stopped at the gate (macOS arm64, AppleClang 17, Release) | the quiet-bar completion report of 2026-09-24 19:56 (after the handle-preserving reissue change); the maintainer decision of 2026-09-25 00:15 UTC+08:00: "The quiet-bar protocol waits for the structural performance prototype's verdict"; the deferred-work review §D | An unpublished prototype branch and its patches. The structural performance prototype's S1 (next row) prototyped the request and the lazy opening | A post-release performance epoch. Done when the receipt gate is asked as often as the once-per-bar gates |
| S1a, kernel quiet-bar driving (structural performance plan) | A bar with nothing live, a flat book and a declined opening is driven in a quiet form: the kernel writes the bookkeeping its four price points would leave (ordinals, the last two driver marks, the floor, the point epochs) without walking them or calling the bar-open callback. Additive host cadence declarations; C hosts declare from their callback table; one C symbol under the PF_API checklist | Structural performance measurements, Linux aarch64 (Cortex-A725), GBench time and `perf stat` instructions, on the profiled tree `b33ea659`, S1a with S1b: no-order floor 0.764 / 0.660 in time (0.718 / 0.656 in instructions), 14 probes 0.958 / 0.921 (0.892 / 0.856), 100 slots 0.972 / 0.956 per slot. A bare kernel host that opts in: idle 0.545× (35 % fewer instructions a bar), market 0.81×, bracket 0.92×. Byte-identical: corpus 312/312, the 132-configuration battery with its hash columns | Ledger finding: "filed for a post-release epoch per the maintainer's cap" (2026-09-24); the decision (2026-09-25); the deferred-work review, §D: S1/S2 ("post-release epoch") | An unpublished prototype branch (five commits on that profiling tree) and its patches | The post-release epoch, with the maintainer decisions listed in the structural performance plan (the API under the existing ruling, the restated gate count) |
| S1b, the Pine lazy opening | The Pine host records what its skipped opening and its uncalled input callback would have written, at the bar's first host callback. Member functions only, no layout change | Measured with S1a. The prototype reduced gate queries per quiet bar from 30 to 15. The current cost test `quiet_bars_allocate_nothing` (`tests/test_adapter_quiet_bar.cpp:1381`) compares allocations with the “nothing live” case (`CHECK(stretch == nothing_live)` at `tests/test_adapter_quiet_bar.cpp:1406`). | As S1a | As S1a. The in-script hash witnesses caught the prototype's one miss (`awaiting_legacy_script_open_ms_`) | As S1a |
| S1c, the held-position wake band | S1 for bars that hold a position with nothing live, 41 % of the median public slot's bars. The host declares a price band, and the kernel calls the opening only when the bar's range leaves it. The adapter derives the band from its margin model and declines when it cannot bound it | Structural performance measurements, a measurement-only upper bound without the band, which is not sound in general: 100 slots 0.776 / 0.716 per slot, 14 probes 0.830 / 0.761, cumulative against the request-core profiling baseline with S1, S2 and the initial quiet-bar protocol implementation | As S1a; the maintainer decision "Fund the price band" | An unpublished measurement-only script | As S1a. Size L, parity risk high: TradingView's margin money rules |
| S2 and S2e, the codegen feature manifest | Codegen states which per-bar hooks and publications a strategy can reach, and the engine skips the others; no manifest means every feature. A median 39 of 52 are statically unreachable, over the 312 corpus strategies and the 100 slots alike. S2e adds two gates that stop the Pine risk ledgers of a strategy with no risk rule | Structural performance measurements, in addition to S1: floor −14 % / −15 % in time (−6.4 % in instructions), 14 probes 0.943 / 0.934, 100 slots 0.942 / 0.945. The nine S2 gates are byte-identical. S2e added about 2–3 % and moved the prototype's adapter hash domain from `pineforge-source-adapter/v4` to its next version | As S1a; the maintainer's cap: "any structural S1/S2 redesign is a post-release epoch" | In the structural performance prototype, unpublished (a regex-based manifest scanner) | A codegen and engine co-change with a corpus re-emission; S2e also needs a maintainer decision on the hash-domain step | <!-- verified HEAD -->
| The kernel quiet-run loop and the Pine quiet calculation | A loop for consecutive quiet bars of a pumped batch at the chart's own timeframe (label and gap checks in the batch preflight, precomputed intervals and session facts, one calculation frame); and skipping a flat bar's post-script hooks when its script issued nothing | Estimated, not prototyped (the structural performance report, section 3.7): about 1,000 instructions a bar for the loop and 800 for the quiet calculation, taking the floor from 3,726 instructions (S1, S2 and D2-A) to about 1,900, or 180–200 ns a bar | As S1a (the structural performance follow-up row) | The structural performance report only | After S1a and S1b |
| PGO | Profile-guided optimisation of the library objects: an instrumented build, a profile-collection run over the bench strategies, a `-fprofile-use` rebuild and the identity gates, per compiler and target, with a staleness gate on the profile | LAYOUT1, Linux aarch64 (Cortex-A725), GCC 13.3, `perf stat`, profiled on 86 slots and timed on the 14 held-out probes: 14.5 % fewer cycles, CPU time 0.865, 7 % fewer instructions, 26 % fewer L1i refills, 36 % fewer front-end stalls, layout spread 9.0 % → 5.1 %, fingerprints identical | the layout-profile acceptance of 2026-09-24 21:45 UTC+08:00: "PGO approved as the last performance change after the code changes (profile staleness)"; the maintainer's cap: "PGO folds into the release work"; the maintainer decision: "release with PGO in the release build"; the deferred-work review §D | Unpublished. The tree carries only LAYOUT1's `-falign-functions=64` | Release work. BENCH4 timed the standard Release build without PGO, and neither BENCH4's nor REL10-ENGINE's scope names it |
| Compact journal records and a history ring buffer (request-core profiles) | Smaller command records and a ring buffer for the request core's history. Since the bounded-journal change, `WorkingRequestCore::history` (`include/pineforge/native_order.hpp:2064`) returns a `JournalView` over `journal_` (`include/pineforge/native_order.hpp:3020`) instead of exposing the former `history_` vector. Compact records and a ring remain the deferred request-core profiling proposal | Request-core profiles, Linux aarch64 (Cortex-A725), `perf` call graphs, inclusive shares: at most 3.68 % of bracket, 11.99 % of re-issue, 4.26 % of market and 3.42 % of the 14 probes (retiring the history alone: 1.64, 4.51, 2.53 and 1.00 %); only part is realisable, since records must still be written | The accepted request-core profiling report (2026-09-24), ruling 1: deferred to the structural performance plan; the deferred-work review, §D: "compact journal records" | The request-core profiling code, merged in #285; its profiles are unpublished | A `native_order` layout epoch |
| A checked-values handoff for executions | `check_execution` (`src/native_order.cpp:7839`) calls `execution_values` (`src/native_order.cpp:7844`); `apply_execution` (`src/native_order.cpp:7863`) calls `execution_values` again (`src/native_order.cpp:7869`). Handing the checked values across needs a public type, an API addition with no layout change | As measured above: 2.21 % of bracket for the two together, about 1.1 % recoverable | Deferral ruling 2: "a public checked-values handoff for executions (~1.1% bracket) -> DEFERRED" | As above | A maintainer decision on the API addition |
| A chunked `trades_` store | Closed trades in chunks rather than one vector; `trades_` (`include/pineforge/engine.hpp:1246`) is protected `BacktestEngine` state, so script ABI | As measured above: on bracket, vector growth 0.64 %, `Trade` moves 0.74 % and `record_close_trade` 0.43 % (at most about 1.4 %); at most 0.35 % on the 14 probes | Deferral ruling 4: "chunked trades_ store (ABI) -> DEFERRED" | As above | An `engine_script_run` epoch that changes the engine's protected layout |
| A zoned chart-day memo (finding 4 of the UTC memo study) | For a continuous or unset session on a non-UTC exchange, `libc_chart_day_key` (`src/source/pine_adapter.cpp:1379`) takes the process timezone lock through `ScopedTimezone` and calls `localtime_r`. The former `on_bar_open` caller is gone. `chart_day_key` (`src/source/pine_adapter.cpp:1398-1418`) selects the arithmetic or library path. The non-UTC monthly Sharpe/Sortino walk, `month_key_local` (`src/engine_metrics.cpp:56`), pays one `localtime_r` per equity point. The UTC memo uses `civil_chart_day_key` (`src/source/pine_adapter.cpp:1346`) and is no longer read by the risk-day path | Not measured on a zoned chart. The UTC path cost 134 instructions a bar before the UTC chart-day memo's memo and 68 after (the UTC chart-day memo, Linux aarch64, callgrind on the floor). The timezone lock profiling: `ScopedTimezone` copies the zone name, which allocates for names of 16 or more characters under libstdc++ | the deferred-work review §D: "the UTC chart-day memo finding 4 (the timezone `localtime_r` memo)", under the maintainer's cap. the UTC memo report: an exact zoned memo "would need the zone's transition table, which belongs in `timezone.cpp`" | None; the UTC memo's witness is `tests/test_chart_day_memo.cpp` | A change to `src/timezone.cpp` that builds an exact zone-transition memo (the timezone lock profiling's Sitka case shows why a shortcut is not exact), byte-identical, with the zoned keys of `test_chart_day_memo` still equal to the computed ones |
| Thread-local reads that remain per call | The per-pump state cache moved the three scopes' writes onto the pump's block, `pump_ambient` (`src/native_execution_consumer.hpp:1014`). A reader still reaches the block through `tl_runtime_ambient` (`src/ta_extremes_volume.cpp:31`): `bar_context` (`src/ta_extremes_volume.cpp:57`), read by every `ExtremeCallWindow::sample` (`src/ta_extremes_volume.cpp:808`), which backs `ta.highest`, `ta.lowest`, `ta.highestbars`, `ta.lowestbars`, `ta.pivothigh` and `ta.pivotlow` and, through an embedded `Highest` and `Lowest`, `ta.stoch`, `ta.wpr` and `ta.range`, and by every `CallBar::step` (`include/pineforge/ta.hpp:284`), once a call of each class whose source or true range moves with the bars (`ta.wma`, `ta.linreg`, `ta.atr` and the like); and `matching_day_partition` (`src/timeframe.cpp:773`), read by the default-anchored `ta.vwap` through `session_day_index`, by `crosses_boundary` on a DAY period (`timeframe.change("D")`) and by the session-period helpers. `decompose_ms_local` (`src/session_time.cpp:260`) reads two thread-locals per call on a zoned clock. The prepared order storage now caches one idle block per token type through `free_block` (`src/native_order.cpp:1143`), replacing the former `free_blocks` vector; prepared allocation and deallocation still reach that thread-local cache. `ema_na_warmup_flag` is read once per EMA, at its first compute. Each bar scope keeps the close one bar back (`previous_bar_close`, `src/ta_extremes_volume.cpp:65`) on the thread itself | One thread-local access per reader call, and one per bar scope. The fourth review, macOS arm64, a dlopen'd tutorial-MACD probe, counted by `_tlv_get_addr` breakpoints and by descriptor patching: 1.000 a bar for one `ta::Highest` and for one default `ta::VWAP`, 1.999 for one `pine_hour` on a New York clock, 0.000 on the no-order floor and with orders. On Linux a TLS-descriptor call costs about 20 instructions: the per-pump state cache's 13 → 4 calls a bar was 260 → 80 instructions (Linux aarch64, GCC 13, callgrind). The accepted integration: 2.00 a bar on the zoned probe 064, 0.08 on probe 008 | None for the TA and day-partition readers: the integration acceptance (ledger, 2026-09-24 23:30 UTC) reads "dlopen TLS 13->0/bar", and the accepted integration's report names only the timezone and order-core residuals. This row is their record | Unpublished (the fourth review's scratch) | A byte-identical change that hands these readers the pump's block without a thread-local read. `ta::bar_context()` is script ABI, so its public declaration stays as it is |
| "audit-off mode", "LTO", "data-oriented layout" | Named in "Maintainer decision 2026-09-25 00:20 UTC+08:00" among the post-release structural items: "S1 bulk quiet bars, S2 per-strategy specialization, audit-off mode, LTO+PGO, data-oriented layout". No engine or campaign document defines, designs or measures the three | None | The maintainer decision | None | Struck from this inventory until a design note defines one of them |

### Recorded witness drift

**PERF-K24's pre-size is dormant under Window retention.** PERF-K24's report
(finding 1) says of the Pine replay that "most of the replay gain comes from"
K4, the batch log pre-size. Since V19-B's step 6 (`08e71bae`) a run under the
default `NativeEventRetention::Window` keeps no driver point and retires its
journal at every script-bar boundary, so K4 has nothing to size.
`reserve_driver_log` (`src/native_execution_consumer.cpp:4918-4923`) returns
unless the retention is Full, and `presize_logs`
(`src/native_execution_consumer.cpp:13088-13099`) sizes no journal under Window.
`NativeRunSpec::event_retention` (`include/pineforge/native_run_spec.hpp:638`)
defaults to Window, and the Pine adapter declares
`NativeEventRetention::Window` (`src/source/pine_adapter.cpp:1143`). K4 still
sizes Full runs (driver log and journal) and Commands runs (journal), and its
witness, `tests/test_native_batch_log_presize.cpp`, runs under Full. PERF-K24's
replay figure (14.9 % less CPU on Linux aarch64) describes the tree before V19-B.
The fourth review's probe showed an idle Window run held 0 driver points and no block of 1 MiB
or more, and the same run under Full holds 66,000 points in one block of
7,509,264 bytes.

**PERF-L4 measured about three receipt reads a bar.** The prototype called for
one read per bar. The measured implementation gated the read when no command
lay above its cursor. That adapter function, `observe_terminal_receipts`, was
removed with the old order path. The historical measurement from `every_gate_is_taken_both_ways`
was
`gate ReceiptRead asked 40996 quiet 33552 live 7444`, against `asked 13248`
for every gate asked once per bar open, so the adapter read 3.09 times a bar
and 82 % of those reads stopped at the gate (macOS arm64, the profiled tree). PERF-L4's
report does not list the narrowing as a deviation. The once-per-bar read
belongs to the deferred D2-B above.

**D2-C's carry witness prints counts that moved at `dbcca850`.**
`rewritten_quotes_carry_alike` (`tests/test_native_settlement_carry.cpp:287`)
prints `rewriting hosts: 12 configurations, <n> fee inputs or rates rewritten,
<m> settlements carried across them`. The row checks only that a carried run
and a re-staged run agree, so both counts are printed, not pinned. D2-C and
The accepted integration recorded 479 and 397. The execution-rate and clock correction's item 5, `dbcca850` ("a current
execution converts at its cursor's rate, threaded; it neither writes nor
restores the host's clock"), moved them to 489 and 412, and K-ULP1's
`deb344b1` did not. Bisected on macOS arm64 with AppleClang 17, Release: 479
and 397 at `6f4ca1a9`, `deb344b1` and `4b00da92`; 489 and 412 at `dbcca850`,
`91d65ad6` and later. On x86-64 GCC 13 the row printed 491 and 407, and its
`l2 hosts` line 1066 of 1308 where the Mac reads 1003 of 1249, because its
fixture drew twice inside one argument list at two call sites and GCC on
x86-64 evaluates such arguments in the other order. The documentation consistency checks took
those draws one per statement, left to right, and `scripts/check_rng_draw_order.py`
keeps the class out: x86-64 GCC 13 (Docker `xplat1-gcc13:amd64`) now prints the
Mac's 489 and 412 and 1003 of 1249, and no Mac output moved.

### Scheduled for the next script-ABI epoch

- **PERF-L4's retired reader slots.** `event_high_water_reader_`
  (`include/pineforge/source/pine_adapter.hpp:2029`) and
  `terminal_receipt_high_water_reader_` (`include/pineforge/source/pine_adapter.hpp:2030`), with their type
  `ReceiptHighWaterReader`, are storage nothing reads or writes since PERF-L4:
  they keep `PineExecutionAdapter`'s layout, which is part of
  `PineStrategyHost`'s and so of the generated script's ABI. They go at the next
  `engine_script_run` epoch, with their two rows in
  `scripts/broker_state_hash_waivers.txt`, which say so.
- **The dead stream seam.** `BacktestEngine::source_stream_entry_comment`
  (`include/pineforge/engine.hpp`) has two implementations, the kernel's
  default and the Pine host's override, and both do nothing. It is a virtual
  of the class every generated strategy derives from, so deleting it moves the
  vtable of every generated script. It goes at the next `engine_script_run`
  epoch (ADR-0001, the row "`source_stream_entry_comment`").

The pending-close projection assertion also fails on main and is tracked
separately. The exit-family lifetime change keeps that assertion unchanged.

## Publication and acceptance

Publish reviewed increments in an evolving draft PR so implementation and
open decisions are reviewable. Draft and CI-first publication may precede
the full compatibility sweep. Before merge, require native proof, unchanged
fixed-population compatibility evidence, the actual gate result, independent
review of the final candidate, and successful `pineforge/verify` and
`pineforge/parity` statuses on the exact PR head. GitHub Actions CI is an
advisory signal. Squash merge and verify the
resulting tree and post-merge checks separately. Never translate a neutral
gate failure into PASS or force baseline promotion.
