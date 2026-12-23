# ADR 0001 — The kernel / source-adapter / codegen boundary (PineScript is a layer, not the core)

- **Status:** Accepted — 2026-09-20. A working record for the project's maintainers; the pages for users are in `docs/pages`.
- **Applies to:** `pineforge-engine` (this repo) and the `pineforge-codegen` transpiler (separate; public source `pineforge-codegen-oss`)
- **Companion:** `CONTRIBUTING.md` (the two-layer rule); `docs/pages/native-engine.md`;
  `docs/design/native-feature-parity.md` (gap inventory + lane roadmap)
- **Reconciled against:** this tree. Every concrete claim below was re-read off the working
  copy and is cited `path:line` in the grammar `scripts/check_doc_anchors.py` enforces, so a
  citation that stops naming its symbol fails a gate rather than rotting quietly.

## Context

`pineforge-engine` grew up serving one job — reproducing TradingView's Pine strategy results
bit-for-bit (the parity campaign) — so it looks like a "Pine engine." The intended architecture is
broader: a **generic backtest + forward-execution kernel** with TradingView parity as an
**optional layer**. The goal this ADR commits to: a user can eventually build on the kernel
**without PineScript** — a C++ strategy with order matching, sizing, fees, margin/settlement, the
magnifier, indicators, higher/lower-timeframe data and session/time math, Pine parity opt-in.

This ADR records that boundary, the rules keeping new work aligned to it, **and where the code
stands against it**. Earlier drafts were written from memory and overstated the separation;
later ones went stale in the other direction, denying capabilities that had since landed. Every
claim here is read off the code, and four checkers hold the parts of it that can be mechanised:
`scripts/check_kernel_residuals.py` (the residual-name tables), `scripts/check_native_feature_rulings.py`
(the ruling table), `scripts/check_kernel_seam_rows.py` (the seam and adapter-written-member rows)
and `scripts/check_doc_anchors.py` (the citations).

## Decision (the target boundary)

Three layers, two of them meant to be optional:

1. **Generic kernel — Pine-agnostic (the reusable core).** The public host is
   `pineforge::NativeStrategyHost` (`native_host.hpp:797`), an abstract subclass of
   `BacktestEngine`. Kernel translation units are named, not inferred: they are the
   members of `PINEFORGE_KERNEL_SOURCES` (`CMakeLists.txt:120`), including the
   `engine_*`, `native_*` and `ta_*` units
   and `pending_order_mirror` (`CMakeLists.txt:141`). The kernel also has headers directly
   under `include/pineforge/`. `add_library` (`CMakeLists.txt:193`) compiles the kernel
   list into `pineforge_kernel`; `PineForge::kernel` is its alias (`CMakeLists.txt:193`).
   The adapter list and the kernel list are disjoint; the default `pineforge` library
   compiles both (`CMakeLists.txt:204`).
   The records of an order's birth, of an exit's legs and of a growing reservation have been
   removed with their headers: the order machine keeps what an order needs, and nothing read
   them any more. The journal of market admissions, `pineforge::admission`,
   was separate: its fields were `strategy()` declaration parameters and its events TradingView
   admission reviews, so it was source-layer state and no kernel translation unit ever consumed
   it. It has been removed, with the scope predicates over it, because nothing read it any more.
2. **Source-adapter parity runtime — optional, TradingView parity.** The
   `PINEFORGE_SOURCE_LAYER_SOURCES` set (`CMakeLists.txt:93`): the `src/source/` units,
   with headers under `include/pineforge/source/` and
   `include/pineforge/compat/pine/`. It maps Pine execution semantics onto the kernel.
   `-DPINEFORGE_BUILD_SOURCE_LAYER=OFF` compiles none of them.
3. **codegen — optional, Pine→C++ translation** (the separate `pineforge-codegen` transpiler, public source `pineforge-codegen-oss`). Translates a
   Pine v6 script into a C++ `GeneratedStrategy` and emits the code that attaches the adapter.
   Translation only; no execution runtime.

**Why the adapter stays in the engine, not codegen.** It is *shared* runtime — one execution
semantics for every strategy — while codegen emits *per-strategy* code: emitting it per strategy
duplicates it, shipping it as a codegen library is "in the engine" renamed. The R4 lowering put
this runtime **on** the kernel; it did **not** move it to codegen.

## How the kernel works (driving it without Pine)

Subclass `NativeStrategyHost`: a **zero-argument** host (`native_host.hpp:797`) carrying the
callbacks, the answering hooks and the request API. The whole surface, field by field, is
`docs/pages/native-engine.md`; this section is the boundary's summary of it.

- **Lifecycle.** `Unconfigured → Ready → Running → Completed | Failed` (`native_host.hpp:20-26`);
  phases `Batch | Warmup | Realtime` (`native_host.hpp:28-32`) — one path runs the batch, then
  continues live. Configure with `configure_native(spec)` (`native_host.hpp:1113`), then feed.
- **Callbacks are not close-only.** `on_native_bar` is the pure-virtual script-bar calculation
  (`native_host.hpp:845`); also `on_native_input` (`native_host.hpp:827`), `on_native_tick`
  (`native_host.hpp:830`), `on_native_timeframe_bar` (`native_host.hpp:837`),
  `on_native_bar_open` — at the modeled opening, before its matching pass
  (`native_host.hpp:841`, `on_native_bar_open` `native_execution_consumer.cpp:10008`) —
  `on_native_recalculate` for every calculation of the run (`native_host.hpp:862`),
  `on_native_sub_bar` (`native_host.hpp:877`) and post-fill
  `on_native_applied` (`native_host.hpp:887`). `on_bar` is `final` (`native_host.hpp:809`).
- **Aggregated coordinates (K-IDX, Option A).** The kernel's
  `NativeCoordinate::interval_index` (`market_driver.hpp:110`) is the sequential
  SCRIPT-bar index even when `input_tf` is finer than `script_tf`. The same
  script coordinate books `PyramidEntry::entry_bar_index`, trade-row indices and
  the inclusive bar metrics (`entry_bar_index` / `exit_bar_index` `engine_orders.cpp:125-126`, `bars` `engine_metrics.cpp:736-737`).
  `NativeCoordinate::input_interval_index` (`market_driver.hpp:115`) names the
  input slot that supplied the point for a host that needs input cadence. Both
  coordinate values are folded by `hash_coordinate`
  (`native_execution_consumer.cpp:1798-1812`) in the native continuation. The Pine
  adapter keeps its pending-book and chart-sampling policy in the source layer,
  reading `context.coordinate.input_interval_index`
  (`pine_scheduler_native.cpp:804`) where Pine still needs input cadence, and
  does not rewrite the kernel's lot or row indices.
- **Requests.** `submit` / `replace` / `cancel` / `submit_market` / `replace_market`
  (`native_host.hpp:1152-1188`), plus `cancel_all` (`native_host.hpp:1197`) and `cancel_where`
  (`native_host.hpp:1203-1209`). A request carries one of five triggers — Market, Limit (with a
  generic market-if-touched `fill_through`, `native_order.hpp:246-250`), Stop, StopLimit, Trail
  (`Trigger` `native_order.hpp:303`); one of **six** intents — `Flatten`, `Reduce`, `Transact`,
  `ReverseTo`, `HostSized` and the kernel-resolved `Sized` (`OrderIntent`
  `native_order.hpp:237`); one of five owner kinds — `Independent`, `WaitForApplied`,
  `BindOpening`, `BindOpenings`, `BindCohort` (`Owner` `native_order.hpp:519`); an OCA-style
  group with cancel-or-reduce effect; a capacity, `ImmediateRemaining` (a native order fills
  whole: a per-point capacity is not offered); and a
  `TriggerAnchor` (`native_order.hpp:330`) that is either the absolute level or
  `FromOwnerFill`, the anchored bracket child.
- **Matching, fills, and who sizes.** The kernel matches geometrically along the bar path and
  fills with slippage, fees, admission and settlement. Sizing has **two** routes: `Sized`
  (`native_order.hpp:170`) is resolved by the kernel from a cash or equity-fraction basis, so a
  bare host needs no override at all, while `HostSized` hands the units to the host — and an
  unresolved `HostSized` whose `resolve_execution_terms` (`native_host.hpp:897`) returns no
  units is a `TermsUnresolved` rejection
  (`TermsUnresolved` `native_execution_consumer.cpp:7840-7841`).
- **Observing executions.** Implement `on_native_applied` (`native_host.hpp:887`) — notifications
  drain FIFO after the outer callback returns — and/or poll `native_events(after_ordinal)`
  (`native_host.hpp:1268`). Do *not* implement
  `NativeExecutionConsumer`: it is the kernel's internal matcher, declared `final`
  (`src/native_execution_consumer.hpp:137`) and bound by the host.
- **The rest of the host surface**, all on `NativeStrategyHost`:

  | What | Surface |
  |---|---|
  | Run state | `native_state()` → `NativeStateView` — kind, phase, `NativeCompletion` BatchComplete / StreamEnded, failure, high water (`NativeCompletion` `native_host.hpp:50`, `NativeStateView` `:282`, `NativeRunPhase` `:41`) |
  | Failure model | `NativeFailureCode` (`native_host.hpp:63-77`); `Failed` is latched, nothing resumes. A throwing callback latches `CallbackException` (`CallbackException` `native_execution_consumer.cpp:7814-7823`) |
  | Cohorts | `cohort_open` (`native_host.hpp:1213`) / `cohort_add` (`:1216`) / `cohort_remove` (`:1219`) — the handle a `BindCohort` owner names |
  | Mid-callback execution | `current_execution_point` (`native_host.hpp:994`), `inspect_current_execution` (`native_host.hpp:1006`) / `execute_current` (`native_host.hpp:1015`) |
  | Margin | The run spec sets initial and maintenance fractions by side and a shortfall multiple (`NativeMarginModel` `native_run_spec.hpp:158-164`). When opening funds fall short, `validate_execution_precommit` (`native_host.hpp:906-909`) can return `AdmitWithHostMargin` (`native_host.hpp:539`). `on_native_margin_call` (`native_host.hpp:911`) reports a liquidation after the fill. |
  | Risk seam | `NativeRiskLimits` (`native_run_spec.hpp:225`) with `native_risk_state()` (`native_host.hpp:1260`); the breach appends a `NativeRiskEvent` to the command history |
  | State reads | `physical_position()` (`native_host.hpp:1223`) / `native_marked_equity(mark)` (`native_host.hpp:1235`) / `native_open_lots(mark)` (`native_host.hpp:1228`), `trail_state(handle)` (`native_host.hpp:999`), and the rest of the query surface in `docs/pages/native-engine.md`, "Reading the run back" |
  | Lookahead hazard | the `Bar` given to `on_native_bar_open` is the *complete* script bar; `current_partial_bar()` (`native_host.hpp:980`) is the lookahead-free bar so far, and `NativeOpenBarView::OpenOnly` (`native_run_spec.hpp:113`) masks that one callback |
- **The run spec is generic, and no longer narrow.** `NativeRunSpec`
  (`native_run_spec.hpp:545`) owns instrument and clock facts, fees
  (`NativeFeeKind` `native_run_spec.hpp:26`), a scalar account FX, close timing, the quantity
  grid, direction and size caps, the intrabar path — and, each opt-in and each folded into the
  continuation identity only when set: the instrument price grid (`NativePriceGrid`
  `native_run_spec.hpp:119`), the per-side broker margin model with its liquidation policy
  (`NativeMarginModel` `native_run_spec.hpp:158`), the account risk block (`NativeRiskLimits`
  `native_run_spec.hpp:225`), the report policy (`NativeReportPolicy`
  `native_run_spec.hpp:68`), calculation timing (`NativeCalculationTrigger`
  `native_run_spec.hpp:104`) and the open-bar view, declared higher-timeframe series
  (`NativeTimeframeSubscription` `native_run_spec.hpp:411`), the auxiliary finer feed
  (`NativeAuxiliaryFeed` `native_run_spec.hpp:444`) and other instruments' feeds
  (`NativeInstrumentFeed`). `initial_margin_fraction`
  (`native_run_spec.hpp:589`) remains the one-scalar admission-only spelling and is mutually
  exclusive with `margin`. Percent and cash sizing are a *request* value, not a spec one
  (`Sized` `native_order.hpp:170`). What the spec still owns none of is source strategy policy:
  the field comments say so, and `scripts/check_adapter_spec_shadowing.py` holds the adapter to
  the fields it actually needs.
- **Feeding data.** Bars enter through the engine's own entry points: `run(bars, n)`
  (`engine.hpp:2633`), the timeframe `run` (`engine.hpp:2635-2640`), the rich begin
  (`run` `engine.hpp:2758-2762`), or `stream_begin` (`engine.hpp:2701-2703`) / `stream_push_bar`
  (`engine.hpp:2707`) / `stream_push_tick(s)` / `stream_advance_time` / `stream_end`
  (`engine.hpp:2719`). `market_driver.hpp` is driver *types* (`NativeCoordinate` `market_driver.hpp:108`), not a feed API; read
  `examples/native/native_market_strategy.cpp` for a host that drives both a batch and a stream.
- **Data / HTF.** The magnifier (`magnifier.hpp`) reconstructs intrabar fills.
  `request.security`-style series **are** reachable from a bare host, as declared series of the
  run's own symbol, or of another instrument whose own bars the host installs as data
  (`NativeRunSpec::instrument_feeds` + `NativeSeriesSource::InstrumentFeed`):
  `NativeRunSpec::subscriptions`, or `declare_timeframe_subscriptions`
  (`native_host.hpp:1053`) from inside `on_native_run_begin`, with
  `on_native_timeframe_bar` (`native_host.hpp:837`) and `native_series_bar`
  (`native_host.hpp:1036`) reading them back, and `NativeAuxiliaryFeed` +
  `NativeSeriesSource::AuxiliaryFeed` for a series finer than the input. The kernel owns the
  aggregation, the `lookahead`/`gaps` delivery rules and the lazy-seal chronology; TradingView's
  `request.security` *semantics* are not in it. `prepare_native_security_feeds` stays protected
  (`engine.hpp:2506-2507`) and `configure_security_evaluators` stays an empty virtual
  (`engine.hpp:2079`) — a host does not register an evaluator by hand — while
  `set_native_security_feed` (`engine.hpp:2662-2663`) is the pre-run door for a series'
  authoritative bars and still throws in-run
  (`guard_native_mutation` `engine_aux_security.cpp:97`).
  Indicators are `ta_*.cpp`, session/calendar `session_time.cpp` / `native_calendar.cpp`, FX
  `configure_native_fx_curve` (`native_host.hpp:1123`).
- **Reporting.** `fill_report` (`engine.hpp:2831`, `src/engine_report.cpp:547`) gives a bare host
  trade stats, and the equity curve is a run-spec choice rather than a host chore.
  `NativeReportPolicy::HostRecorded` (the default) leaves the series to the host, whose
  `record_equity_point` / `update_equity_extremes` remain protected
  (`update_equity_extremes` `engine.hpp:2157`, `record_equity_point` `engine.hpp:2193`);
  `KernelRecorded` has the consumer mark one point per script calculation, and
  `KernelRecordedAtHostMarks` records the same series at the host's own marks.
  `report_open_position_at_end` books the still-open position as a mark-to-market row under
  `KernelRecorded`. Under `HostRecorded` an unrecorded curve still degenerates —
  `compute_equity_stats` answers its defined empty-curve metrics with no error (`src/engine_metrics.cpp:937-961`,
  consumed by `fill_metrics_section`, `src/engine_report.cpp:846`) — which is why the policy exists.
- **Reproducibility.** Two digests, one wrapping the other. `native_continuation_hash()`
  (`native_host.hpp:1329`) returns the consumer's event/continuation hash. **A digest names
  the run's inputs** (rule 2): the timezone identity enters it as the zone's *content* —
  kind, effective definition and `TimezoneIdentityDescriptor::resource_digest`, an FNV-1a
  over the zone files the resolver read (`native_calendar.hpp:256`) — and never as
  `zoneinfo_root` or `resource_paths`, which are where this machine keeps that content and
  are not inputs of the run. The timezone-content identity change ruled and made it so; before it, one binary on one
  host answered two digests for one run with nothing but `$TZDIR` between them, and no two
  hosts ever agreed. A tzdata release that rewrites the zone's rules still moves the digest,
  because the run then read different rules (`tests/test_native_continuation_portable.cpp`,
  measured equal on macOS/arm64 and Linux/aarch64 at tzdata 2026c).
  `broker_state_hash()` (`engine.hpp:3132`)
  folds that hash with position and lot state under the pinned domain
  `pineforge-broker-state/v22` (`engine_state_hash.cpp:79`), the closed rows as their count and
  a running digest each final row folds into once; it is the one exported to C as
  `strategy_broker_state_hash` (`c_abi.cpp:799`). A host folds its **own** durable state into it through
  `hash_host_extension` (`engine.hpp:1073`), whose deprecated spelling
  `hash_source_extension` (`engine.hpp:1086`) the generic default forwards to. Per-bar rows of
  the same hash are recorded under `KernelRecorded` with the recording switch on.

## How the source-adapter reflects Pine for parity

`src/source/` reproduces TradingView's Pine broker by translating each TV rule
into kernel driving — never by special-casing the kernel *for a specific script*.
`PineStrategyHost` presents the script bar. The order link translates the calls
and supplies the account, market and calculation settings to the order machine.

- **Execution and observation.** The former Pine execution-terms and precommit
  overrides, including the `AdmitWithHostMargin` path, have been removed.
  `OrderLink::entry` (`src/source/order_link_calls.cpp:237-263`) passes the order
  and the current account snapshot to the entry rules. The host receives ticks
  in `on_native_tick` (`pine_strategy_host.cpp:926`); `on_native_applied`
  (`pine_strategy_host.hpp:474`, `pine_strategy_host.cpp:1082`) notifies observers after
  settlement, for the fill of a script's call and of a native order
  that the host sends beside them. Those orders stand in the order link's machine
  (`src/source/order_link_requests.cpp`), and the driver decides at their turns through the
  run's one queue (`NativeOrderLink::Queue`). The host opts into excursion ownership (`owns_lot_excursions`
  `pine_strategy_host.hpp:470`); the link reads open and closed extremes from
  the account. The earlier kernel/adapter differential study compared the
  former host and kernel excursion models
  in `tests/test_e19_excursion_tape.cpp`: where they
  differed, the kernel gave the expected value — the host masked an entry-bar extreme a stop
  filled at the open never saw, folded the exit bar's extreme after an at-open exit, and folded
  the whole entry bar into a `calc_on_order_fills` scratch that should read 0 / 0. The
  lowering moved the excursion cells of 335 trades in 19 corpus probes: 324 now equal
  TradingView's, 11 moved closer, none farther (the private fixture set `e19_allin_trim` holds the tape of the all-in
  residual's own entry-bar call).
- **Close processing and priority.** The link receives `process_orders_on_close`
  (`src/source/order_link.cpp:258`). It drives the close round in
  `closing_print` (`src/order_run.cpp:179-189`); the projected native
  `close_execution` (`pine_adapter.cpp:907`) says `AfterCalculation` then. No
  order of the link stands in the driver's own round there.
  The old retained-parent predicate and `update_l4c_priority` are gone.
  The order machine ranks orders with `priority`
  (`src/order_machine.cpp:390-396`).
- **Exit legs and birth.** The standalone activation, suspension and revival
  selectors, the placement evidence and the historical birth predicate were
  removed. The machine attaches exits
  in `attach` (`src/order_machine.cpp:2445-2488`) and reviews their reservations in
  `review` (`src/order_machine.cpp:2402-2443`).
- **Trail and tick conventions.** The old adapter trail and trigger helpers
  and terms override are gone. The link passes the trail fields in
  `exit_call` (`src/source/order_link_calls.cpp:379-385`). The machine resolves
  levels in `resolve` (`src/order_machine.cpp:275-296`) and checks for
  crossings in `next` (`src/order_machine.cpp:3019-3021`).
- **Money arithmetic.** Ten-significant-digit half-up money (`money_round`
  `order_action.hpp:524-526`).
- **Quantity dust.** The old `on_native_applied` dust sweep is gone.
  Orders are sized in whole steps (`cut` `src/order_machine.cpp:1083-1086`).
  The earlier adapter erased lots at or below `kQtyEpsilon` inside a live book and at a flat
  reset — broader than `ab9714be`, which reset only a whole book at or under that size. Measured
  by the kernel/adapter differential study (`tests/test_pine_dust_sweep_paired.cpp`): TradingView's decimal
  quantities leave no remnant row on a `lab tv` tape, which the Pine host books row for row
  while a bare host books four 2.8e-17-unit dust rows beside them. The adapter state consolidation measured every
  quantity-epsilon comparison of the Pine host and adapter, 85 of them, over three seeded
  witness families (5,500 runs) and the 610 CTest rows that link the library: 32 decide
  somewhere (their exact form answers differently), 50 never do, and three are unreached. Made
  exact, the sweep and three floors' `+1e-6` (the lot floor, the percent-exit floor and the 4x
  restore's second floor) fail tape-pinned rows (`test_pine_dust_sweep_paired`,
  `test_tv_money_band_l4b`); `quantity_tolerance` is not their rule (its row below).
- **Close reservations.** `OrderLink::close` (`src/source/order_link_calls.cpp:297-313`)
  numbers calls by site; a call without a site has number zero. The separate
  POOC reservation-growth predicate was removed. The machine reserves steps
  against each lot in `review` (`src/order_machine.cpp:2402-2421`), where
  `LotClaims::take` limits the claim to the steps left (`src/order_machine.cpp:174-192`).
- **Margin.** The link supplies long and short fractions (`margin_long`
  `src/source/order_link.cpp:225-226`). The account checks admission in
  `asked` (`src/order_money.cpp:272-314`). At each account check the link reads
  `AccountTurn::balance` (`src/source/order_link.cpp:634-638`). The account
  applies the maintenance fraction for the held side in `assess`
  (`src/order_money.cpp:91-116`). It sizes a call with `margin_steps`
  (`include/pineforge/order_action.hpp:635-648`), using the account's
  `call_multiple` (`include/pineforge/order_money.hpp:62`).

  **Historical measurements of the retired path.** The kernel/adapter differential
  study (the private test `test_adapter_margin_schedule_differential`: the same bars and orders through the
  adapter and through a bare host whose hooks answer TradingView's money and slice): the pre-open
  slice parted from the kernel's point, and from `ab9714be`, on the one-contract band and on the
  restore's `+1e-6` floor until the adapter state consolidation sized it through the shared rule, and on the frozen
  units until the margin-schedule correction froze a default-percent stop entry above 100 % at its snapped
  level, or at the signal close when marketable, as TradingView's own tapes show it does
  (its book and its entry-bar call are that quotient's, never the fill's; `ab9714be` sized such an
  entry at the fill); with both it books the kernel's units; a gap-open breach executes at the
  open, sized on the open's money, where no kernel check kind does; the opening gate declines a
  1x long whose entry fee `AdmitWithHostMargin` admits, and admits a gap-up add the adapter
  refuses against its signal-time equity. A leveraged opening is checked on its own entry bar:
  TradingView's own tapes (a private fixture set) book its margin call on that
  bar at its low, as the kernel's `AfterApplied` point does, so `on_applied` admits that point
  for a leveraged opening's entry bar (the margin-schedule correction; until then the adapter booked the
  call a bar late or not at all, the divergence the kernel/adapter differential study recorded). Since the intrabar margin correction
  it does so on every opening-side fill of that bar -- an add to a book carried in from an
  earlier bar included -- and under `process_orders_on_close` and `calc_on_order_fills`
  (`leveraged_entry_bar_checked`): further TradingView tapes of other opening and add shapes book the call
  on that bar at its low, which the kernel's post-fill point now reaches when the fill was
  matched on the way down to it (the rule-2 row below). A magnified or timestamped-FX run keeps
  its own route, and the default-percent stop entry the pre-open slice answers for keeps that
  slice's verdict (`preopen_slice_class`). Under the bar magnifier the adapter admits the kernel's
  `IntrabarSample` points (`intrabar_sample_checked`) on a leveraged long -- plain, under
  `process_orders_on_close` or under `calc_on_order_fills` -- and on a short at any margin, plain
  or under `calc_on_order_fills`: TradingView's magnified broker books its call at the first
  lower-timeframe low that crosses and again at each later one that crosses the reduced book's
  line (the private fixture set `intrabar_margin`, 20 tapes). TradingView samples its own 2-minute
  intrabars on a 15-minute chart (its bar magnifier table; `request.security_lower_tf` prints
  them, each owned by the chart bar holding its last minute), and since the TradingView intrabar import so
  does the adapter: a magnified run's lower path is TradingView's intrabars, built from the
  host's finer feed at the table's timeframe with that ownership, between the chart bar's own
  open and close (`tradingview_magnifier_bars`, `src/source/magnifier_intrabars.cpp`), and the
  adapter books all 20 tapes' calls (walking the feed's own minutes, it parted on six).
  A `calc_on_order_fills` refill on that path fills at TradingView's next fill point -- the
  chart bar's open, then each intrabar's open twice and its two extremes, never its close
  (`next_input_waypoint`, `coof_waits_for_next_sub_bar`; the private fixture set `magnifier_intrabars`,
  72 of 72 cascades). A full-margin long (its one-contract money call) and a short under
  `process_orders_on_close` keep their routes there. A margin call books the nearest tick of the
  print it fired at, as TradingView's market fills do, where a stop or limit crossed at its own
  off-grid level keeps its directional tick (`source_margin_fill_price`;
  the private fixture set `half_tick_rounding`, the intrabar margin correction).
- **Another symbol's request.security.** The kernel holds another instrument's installed
  feed and merges it per input bar for a native host (the rule-2 row "Wave XSYM-D" below); the
  adapter owns the Pine side: the symbol-key `register_security_eval` overload, the merge per
  chart bar by the barmerge flags, also on a chart cut from finer bars, the payload run in the
  requested context (`bar_index`, `time_close` and `syminfo.*`), `ignore_invalid_symbol`, the
  fail-closed refusal of a site whose feed is missing, and the recorded request series
  (TradingView's per-chart-bar fundamentals) no kernel decision reads
  (`src/source/pine_security_eval.cpp`).
- **Calculation timing.** The link supplies `calc_on_order_fills`
  (`src/source/order_link.cpp:257-258`). The walk calls the script at a close,
  at every point when requested, or after a fill when allowed
  (`Run::point` `src/order_run.cpp:21-32`). The scheduler restores the
  script state after a non-closing fill calculation (`restore_coof_script_state`
  `pine_scheduler_native.cpp:937`). The old waypoint deferral, first-open
  loop guard and grouped-stop suppression helpers were removed.
- **Pine language state and harness flags.** Series, the tick-level barstate flags and
  position-view freezing (`PineLanguageState` `pine_language_state.hpp:12`); the session flags,
  `PineStrategyHost` members since the kernel session-day integration (`session_ismarket_`
  `pine_strategy_host.hpp:2158`). `scheduler_update_session_state`
  (`pine_strategy_host.cpp:4391-4400`) notes the kernel's session-day facts; the first read
  of a flag asks `SessionFlags::update` (`pine_strategy_host.cpp:4437-4641`), which also uses the chart's
  trading dates to detect a new day. The two last-bar flags go by the timetable, not by the
  kernel's close facts, and the plain `session.isfirstbar` / `islastbar` pair includes
  extended hours: both are Pine policies. Generated code reads these members on the chart and
  inside a `request.security` payload alike; there each of them is the requested bar's own flag, for every
  symbol and timeframe, with lookahead and on an extended-hours chart too (`requested_session_flags`
  `pine_strategy_host.cpp:4804`). `session.ismarket` is the kernel's `in_session` fact. A check of the
  time of day at the bar's open would miss on TradingView's tapes the week's opening bar of a weekday-masked
  overnight session and every bar of an all-day session, where the kernel's fact is right on every bar (the kernel/adapter differential study).
  It would also put a bar that opens
  inside a break out of market, which the kernel's fact holds in market; `barstate_islast_`, still a
  BacktestEngine member (`engine.hpp:1812`) only this host writes; the live-tail /
  probe-suppress overrides (`set_realtime_tail` `pine_strategy_host.hpp:737`,
  `set_probe_suppress_tail_logic` `pine_strategy_host.hpp:750`), whose live-probe protocol is
  also a Pine policy. The session flags do not read it: a forming bar is last only where it
  reaches the end of its day.

Under one exit ID a script takes units from a lot once. The adapter says so with a
value on every call (`terms` `include/orders/call.hpp:63-68`). At the fill
`State::spend` (`src/order_machine.cpp:2539-2542`) records the ID with the lot. On a
later call `own_exit` (`src/order_machine.cpp:2553-2566`) looks it up, and
`reserve_cover` (`src/order_machine.cpp:2581-2637`) skips that lot. Another opening
has its own lot number. Cancelling an unfilled exit withdraws the reservation without
recording a fill (`cancel` `include/orders/call.hpp:559-581`).

Each rule matches a specific TradingView behavior and is cited in source as `ab9714be FILE:LINE`.
`ab9714be` is a commit **of this repository** (#253, the parent of the adapter-lowering slice) —
the last tree holding the retired legacy Pine loop, so a citation is read with
`git show ab9714be:src/source/pine_fills.cpp`, not against TradingView source. Of the 270
citations, 264 are in `src/source/` and its headers; 6 sit in kernel files
(`engine_execution.cpp` twice, `engine_consumer.cpp`, `market_driver.cpp`,
`native_execution_consumer.cpp` and `engine.hpp` once each).

## Current state vs. target (read before relying on "without Pine")

- **The kernel is a separately linkable artifact.** `add_library`
  (`CMakeLists.txt:193`) builds `pineforge_kernel` / `PineForge::kernel` from
  `PINEFORGE_KERNEL_SOURCES` alone, with the same flags `pineforge` uses, in **both**
  configurations. `libpineforge.a` still carries the adapter beside the kernel by default;
  `-DPINEFORGE_BUILD_SOURCE_LAYER=OFF` (`CMakeLists.txt:43`) compiles no source-layer
  translation unit, installs no `include/pineforge/source/` or `compat/` header, and drops every
  Pine-bound target and every test TU that reaches one. `scripts/ci_verify.py kernel` is that
  configuration's profile, with a row floor (`KERNEL_MIN_TESTS`), and
  `scripts/check_native_include_independence.py --kernel-archive` proves the archive links
  standalone with `nm` over its defined and undefined symbols and no whitelisted symbol. Every
  `src/source/` unit is inside `PINEFORGE_SOURCE_LAYER_SOURCES` (`CMakeLists.txt:93`).
- **Include independence already holds.** No kernel translation unit reaches a source header —
  `sha256:fbdeedc1852f2bd21a55f73c96d1ccf230d874930aedf800c09d8b5cf98f7cdf` engine_aux_security.cpp:6-14, for instance, pulls only `engine_internal.hpp`, `native_execution_consumer.hpp`, `native_rows.hpp`, `native_feed_period.hpp`, `cache_policy.hpp`, `run_failure.hpp`,
  `ta.hpp` and std headers. No kernel signature names an adapter type either: the rich begin
  bridge takes the host overrides as a plain `const void*` (`engine.hpp`, `execution_consumer.hpp`)
  and forwards it as `overrides_opaque` (`native_host.hpp:710`), which the kernel never dereferences; the
  source host casts it back (`pine_strategy_host.cpp`). `check_native_include_independence.py`
  therefore whitelists no source symbol at all.
- **Of the rules earlier drafts named, one survives as code, and it is hashed.** The
  ten-significant-digit money rule **was** a comment block in `engine.hpp` (35 lines, lines
  927-961 of that tree, between `round_to_mintick` and `bar_fill_price`), deleted by the detached-comment and mask cleanup;
  the lines 73-180 earlier drafts cited are and were live code (`ClosedLotExcursionFacts`,
  `PyramidEntry`, `Trade`, each with its own doc). The rule is
  `money_round` (`order_action.hpp:524`). `strategy.close` batching and the entry-id ledger
  are **gone** from the kernel — the ledger is adapter state (`close_logical_units_`) and
  only names survive in comments. The order machine checks margin at the rate for the
  held side. String-sentinel decoding of adapter-written comments is also gone:
  `closed_trade_close_cause` (`src/engine_trade_accessors.cpp:143`) reads a typed
  `execution::CloseCause` off the row, compares no string, and answers `3` for a *kernel*
  liquidation as readily as for the adapter's. What is live is one pair of hashed Pine-shaped
  lot flags: `skip_entry_bar_high` / `skip_entry_bar_low` (`engine.hpp:266-267`), hashed
  (`skip_entry_bar_high` `src/engine_state_hash.cpp:111`) and, since the detached-comment and mask cleanup, set by no host at
  all: a host that owns lot excursions declares where its fill sat
  (`declare_opened_lot_entry_bar_mask` `src/engine_path_resolve.cpp:90`). The Pine host
  opts into `owns_lot_excursions` (`pine_strategy_host.hpp:470`); the kernel
  derives the pair — the intrabar-fill excursion mask. Rule 5 is now scoped to that pair's storage; the comment residue it also covered was
  deleted by the detached-comment and mask cleanup (Section A below).
- **The wider coupling inventory, re-derived.** `docs/design/native-feature-parity.md` §2.ii
  lists the kernel↔TradingView couplings; three of the ones earlier drafts named are closed.
  The legacy Pine path resolver is **gone**. Native requests use the matcher
  (`src/native_matching.hpp` driven by `NativeExecutionConsumer`). `resolve_exit_path_fill` has
  no declaration, body or test-only copy, and neither has the old search for a stop
  entry's first touch, `entry_stop_first_touch`.
  The Pine `request.security` *semantics* left the kernel for
  `src/source/pine_security_eval.cpp`; what stays is the generic evaluator registry
  (`SecurityEvalState` `engine.hpp:1878`), ruled by design §2.ii row m (the kernel keeps the
  registry, the aggregator and one generic step), and the authoritative-feed store, ruled below
  (Section B's authoritative-feed row, with design §2.ii row s).
  What remains, each with a ruling in this document: the comparison band in kernel TA
  (`float_band_eq` `ta_compare_band.hpp:38`), the TV-named fields of the frozen
  `pf_pending_order_v1_t` mirror, and the lot-flag pair above.
- **The C API trades.** Two disjoint runtime inventories, both pinned.
  `src/c_abi.cpp` implements the **125** codegen-facing runtime `PF_API` symbols that
  `scripts/check_c_abi_runtime.py` pins by name, and `src/native_c_host.cpp` implements the
  **46** additive symbols of `<pineforge/native_c_api.h>`. A C host creates a host from a
  callback table (`strategy_native_host_create_v1` `native_c_api.h:2574`), runs a batch
  (`strategy_native_run_v1` `native_c_api.h:2606`), and **submits, replaces, cancels and
  executes** orders — `strategy_native_submit_v1` (`native_c_api.h:2636`), `_replace_v1`
  (`native_c_api.h:2658`), `_cancel_v1` (`native_c_api.h:2698`), `_cancel_all_v1` (`native_c_api.h:2702`), `_cancel_where_v1` (`native_c_api.h:2723`),
  `_execute_current_v1` (`native_c_api.h:2744`) — under the kernel's own legality rule. Streaming needs no new
  symbol: the whole `strategy_stream_*` family takes that handle unchanged. The header's
  COVERAGE block carries one line per public member of `NativeStrategyHost` with either its C
  spelling or the reason it has none, and `scripts/check_native_c_api_surface.py` proves the
  block is exactly that class's public surface. `strategy_create` / `run_backtest` stay
  codegen-emitted (`include/pineforge/pineforge.h:596-614`), which is why a C host frees its report
  with `strategy_native_report_free_v1`. The 1.0 boundary is the table "The 1.0 C boundary" in
  `docs/pages/native-engine.md`: every C++ capability the C surface does not expose, with its
  reason and the checker row that pins it (a COVERAGE `[--]` row, an `ENUM_TWINS` exclusion or a
  `C_V1_EXCLUSIONS` row of `scripts/check_native_c_api_surface.py`). 1.0 claims no C/C++ parity
  beyond the declared fields and calls.
- **The examples are a gated target with executed assertions.** Eighteen Pine-free hosts ship
  under `examples/native/` — sixteen C++ and two C. Each C++ host includes one public kernel
  header: `<pineforge/native_host.hpp>`, or `native_toolkit.hpp`
  (`native_bracket_strategy.cpp`) or `native_module.hpp` (`native_market_strategy.cpp`,
  `native_selected_strategy.cpp`), both of which include `native_host.hpp`. Each C host includes
  `<pineforge/pineforge.h>`, which includes `native_c_api.h`. Every one links `PineForge::kernel`
  and checks its own numbers before it prints its summary line. `PINEFORGE_BUILD_EXAMPLES`
  (`CMakeLists.txt:37`, default OFF) builds them (`add_subdirectory` `CMakeLists.txt:489`) and
  registers each as a CTest row that runs through `examples/native/run_example.cmake`, which
  fails on a nonzero exit, a signal **or** a missing summary line — so a row asserts
  both, which a bare `PASS_REGULAR_EXPRESSION` cannot. `scripts/test_example_runner.py` proves
  the runner fails in each of those ways and that no `example_*` row sets a property that would
  override its verdict. Each example is compiled `-UNDEBUG`, so an `assert()` in one aborts its
  row instead of vanishing under Release. The `release` and `kernel` profiles of
  `scripts/ci_verify.py` both turn the option on and both refuse a configure in which an
  example's compile line leaves `NDEBUG` defined.

## Residual TradingView-named surface in the kernel-only archive (the rulings the vocabulary gate holds)

Measured on this tree over `libpineforge_kernel.a` (the archive built with
`PINEFORGE_BUILD_SOURCE_LAYER=OFF`) by the checker the `kernel` profile of
`scripts/ci_verify.py` runs right after the build (stage `kernel-residuals`; the
same check is the CTest row `test_kernel_residuals` in every profile):

```
python3 scripts/check_kernel_residuals.py --archive build-ci-kernel/lib/libpineforge_kernel.a
```

The checker reads two surfaces: the archive's linkable surface — `nm -C` over
the archive (defined and undefined symbols, demangled; the platform's C-symbol
underscore is not a second name) and `strings -a` over a copy whose debug
information has been stripped, so a `-g` build's DWARF names are not mistaken
for residue (the gap-residue check) — and, since the kernel vocabulary cleanup, every header the kernel
profile installs (the CMake install rule's own exclusions), comments stripped.
It also reads the string literals of the translation units the
archive was built from (`PINEFORGE_KERNEL_SOURCES` in `CMakeLists.txt`, which
must be exactly the archive's members) and of the `src/` headers they include:
whether a literal's bytes stay contiguous is the compiler's choice, and GCC 13 on
x86-64 builds the kernel's liquidation ticket from a 16-byte vector constant and
an overlapping 8-byte immediate, so that one archive's `strings -a` carries no
`__kernel_liquidation__` although that older build wrote it (clang and aarch64 GCC keep
the array). It matches the residual vocabulary, whole identifiers only, against
the **first column** of the tables in this section. The vocabulary is fixed in the script
(`IDENTIFIER_PATTERNS`, `PHRASE_PATTERNS`): an identifier containing `pine` (not
`pineforge`), `tradingview`, `barmerge`, `coof`, `pooc`, `market_admission`,
`calc_on_order_fills`, `process_orders_on_close` or a `tv` segment, and since
the wider vocabulary, also a `strategy()` declaration parameter (`pyramiding`, `default_qty`,
`calc_on_every_tick`, ...), the namespace `syminfo` or `barstate`, or the
underscore spelling of a Pine member whose namespace word is generic
(`strategy_entry`, `ta_ema`, `request_security`, `security_lower_tf`,
`session_ismarket`, `gaps_on` / `lookahead_off`: the member names are listed, so
`strategy_native_*` and `ta_misc` stay the kernel's own); a text containing
`strategy.<name>`, `ta.<name>`, `request.security`, `barmerge.<name>`, a dotted
`session.` / `barstate.` member or a `__name__` sentinel label, where `<name>`
is a Pine member and not a C/C++ file suffix (`ta.ema` is a call, `ta.hpp` is
this project's header, which a sanitizer build writes into rodata as a real
literal). Since the documentation consistency checks (the fourth review X12) it also reads the camel-case
`Tv` / `TV` spelling (`TvRound`, `TVSession`), the bare session-bar flags
(`islastbar`, `isfirstbar`), the chart-type and trade-date built-ins (`heikinashi`,
`renko`, `tradingday`), the word `Pine` in a text, and Pine's other dotted namespaces
(`timeframe.`, `input.`, `str.`, `math.`, `matrix.`, `map.`, `array.`, `line.`,
`label.`, `box.`, `table.`, `xloc.`, `syminfo.`, `format.`, `currency.`,
`dayofweek.`, `color.`, `chart.`, `ticker.` and the rest of `PINE_NAMESPACES`), where
the namespace must open the dotted run (a compiler's `l_switch.table.<symbol>` label
is not Pine's `table.`). Every match must be listed exactly — an identifier by its
name, a text by its exact words — and every listed match must still be in the archive,
the installed headers or a kernel source literal, so a lane that adds a name
adds its row and a lane that removes one removes its row. A ruled name covers that
name alone (a symbol, a code identifier, a string that is only the name) and never a
text that contains it: until lane H-DOCGATES the bare words `Pine` and `syminfo`,
ruled as names, passed any text such as "match Pine semantics exactly" or
"syminfo.tickerid must be set". A row whose second column says "no archive symbol"
rules its names and texts for the installed headers alone, and the checker fails when
the archive or a kernel source literal carries one. A row whose second column says "absent under NDEBUG"
rules an `assert` text that only the debug and sanitizers profiles compile in; a release
archive carries none, so the checker does not call that row stale. A sanitizer build's type
descriptors quote a type's name (`'struct SymInfo'`), and such a line is judged as that name,
not as a text. A name that is not in these tables fails the
`kernel` profile. The key line counts only the rulings the vocabulary reads — the
mechanism tables below are parsed too, but their first columns (`priority`,
`keep_binding`, `NativeRunSpec::event_retention`, ...) match no pattern — and the
`kernel` profile floors those two counts (`ADR_RULED_IDENTIFIERS_MIN`,
`ADR_RULED_TEXTS_MIN` in `scripts/ci_verify.py`), so a ruling cannot leave with its
name unless the change also lowers the floor. The audit's original probe is a subset of that vocabulary and
still reads exactly the seventeen `pine_*` names:

```
strings -a build-ci-kernel/lib/libpineforge_kernel.a | grep -iP 'pine(?!forge)|tradingview|barmerge'
```

Every match is one of the rows below: the field names of the frozen pending-row
POD and the three `last_error` texts, and, since the wider vocabulary and
second surface, frozen C export names, codegen-ABI members of `BacktestEngine`,
the kernel's own sentinel labels and the installed-header spellings of the
generated-code runtime, and, since lane H-DOCGATES, that runtime's own texts, each
ruled by its words. Each is listed here with its ruling. In the first column, double backticks preserve literal backticks and omit one padding space at each end when both are present.

| archive string or installed-header name | where it comes from | ruling |
|---|---|---|
| `pine_exit_activation_present`, `pine_exit_activation_direction_at_birth`, `pine_exit_activation_entry_bar_at_birth`, `pine_exit_activation_cursor_price_at_birth`, `pine_exit_activation_owner_cycle_at_birth`, `pine_exit_activation_stop_level_at_birth`, `pine_exit_activation_limit_level_at_birth`, `pine_exit_activation_limit_continuation_present`, `pine_exit_activation_limit_continuation_fill`, `pine_exit_activation_limit_continuation_cause` | reflection table of `pf_pending_order_v1_t` (`src/pending_order_mirror.cpp`, `include/pineforge/pending_order_mirror.hpp`) | **frozen by ruling** (design §2.ii row i): the POD is an append-only C ABI contract read by `strategy_pending_order_get`; its field names are the contract, and `strategy_pending_order_layout` publishes them so an FFI consumer builds its struct from the runtime's own table. The neutral view is `native_working_requests()` / `strategy_native_working_*`. |
| `pine_frozen_market_instruction_kind`, `pine_frozen_market_instruction_own_units`, `pine_frozen_market_instruction_target_id`, `pine_frozen_market_instruction_target_id_hash64`, `pine_frozen_market_instruction_target_id_truncated`, `pine_frozen_market_instruction_transaction_units` | same reflection table | **frozen by ruling** (§2.ii row i), as above. |
| `pine_birth_reach` | same reflection table | **frozen by ruling** (§2.ii row i), as above. |
| `tv_carry_qty` | same reflection table | **frozen by ruling** (§2.ii row i). The adapter reports the held units carried into the last call the order took. |
| `coof_suppress_stop_on_entry_bar`, `coof_suppress_limit_on_entry_bar`, `created_during_coof_recalc`, `coof_born_at_close_recalc`, `coof_born_mid_bar`, `coof_cascade_seg_i`, `coof_cascade_inflight_fires` | same reflection table | **frozen by ruling** (§2.ii row i), as above. `coof` abbreviates calc-on-order-fills, the adapter's fill re-entry schedule (`PineStrategyHost::on_native_applied`); the kernel translation unit holds the reflection row — name, C type, offset, size — and never a value: the values are projected by the source layer alone (`PendingIntentView::copy_v1`, `src/source/pine_adapter.cpp`), and on a bare host `strategy_pending_orders_len` is 0, so no kernel decision reads or writes these fields. |
| `pooc_global_full_exit_dynamic_qty`, `pooc_global_full_exit_tracks_bound_adds`, `pooc_global_full_exit_bound_add` | same reflection table | **frozen by ruling** (§2.ii row i), as the `coof_*` row: `pooc` abbreviates process-orders-on-close, the adapter's `NativeCloseExecution::AfterCalculation` projection; values are source-layer projections, the kernel holds the row. |
| `market_admission_observation_present`, `market_admission_observation_command`, `market_admission_observation_kind`, `market_admission_observation_birth_cause`, `market_admission_observation_birth_bar`, `market_admission_observation_birth_timestamp`, `market_admission_observation_birth_cursor_domain`, `market_admission_observation_birth_cursor_position`, `market_admission_observation_birth_cursor_index`, `market_admission_observation_birth_cursor_count`, `market_admission_observation_birth_cursor_price`, `market_admission_observation_birth_first_fill`, `market_admission_observation_birth_last_fill`, `market_admission_observation_birth_evaluation_ordinal`, `market_admission_observation_id`, `market_admission_observation_id_truncated`, `market_admission_observation_id_hash64`, `market_admission_observation_requested_quantity`, `market_admission_observation_quantity_type`, `market_admission_observation_buy`, `market_admission_observation_prices_limit`, `market_admission_observation_prices_stop`, `market_admission_observation_oca_name`, `market_admission_observation_oca_name_truncated`, `market_admission_observation_oca_name_hash64`, `market_admission_observation_oca_type`, `market_admission_observation_configuration_process_on_close`, `market_admission_observation_configuration_calc_on_fills`, `market_admission_observation_configuration_magnifier`, `market_admission_observation_configuration_fill_recalculation`, `market_admission_observation_configuration_scheduler`, `market_admission_observation_configuration_slippage`, `market_admission_observation_configuration_pyramiding`, `market_admission_observation_configuration_default_quantity_type`, `market_admission_observation_configuration_default_quantity_value`, `market_admission_observation_configuration_long_margin`, `market_admission_observation_configuration_short_margin`, `market_admission_observation_configuration_commission_value`, `market_admission_observation_configuration_commission_type`, `market_admission_observation_configuration_pointvalue`, `market_admission_observation_configuration_fx`, `market_admission_observation_configuration_quantity_step`, `market_admission_observation_configuration_mintick`, `market_admission_observation_configuration_risk_direction`, `market_admission_observation_configuration_loss_days_limit`, `market_admission_observation_configuration_drawdown_limit`, `market_admission_observation_configuration_intraday_loss_limit`, `market_admission_observation_configuration_position_limit`, `market_admission_observation_configuration_fill_cap_active`, `market_admission_observation_configuration_risk_halted`, `market_admission_observation_bar`, `market_admission_observation_placement_side`, `market_admission_observation_placement_cycle`, `market_admission_observation_prior_close_quantity`, `market_admission_observation_held_quantity`, `market_admission_observation_held_entries`, `market_admission_observation_realized_equity`, `market_admission_observation_placement_equity`, `market_admission_observation_signal_close`, `market_admission_observation_quantized_fixed_quantity`, `market_admission_observation_original_sizing_present`, `market_admission_observation_original_sizing_quantity`, `market_admission_observation_original_sizing_equity`, `market_admission_observation_original_sizing_price`, `market_admission_observation_original_sizing_mark`, `market_admission_observation_original_sizing_fx`, `market_admission_observation_explicit_equity`, `market_admission_observation_explicit_price` | same reflection table: the frozen mirror of the log of admitted orders that a script's run kept (`pineforge::admission`; design §2.ii row o). The log is gone, its fields stay in the C record | **frozen by ruling** (§2.ii rows i and o): the sixty-eight names are the C contract for one observation of that log. Its `Configuration` fields were `strategy()` declaration parameters, its events the reference platform's admission reviews. `PendingIntentView::copy_v1` still fills `market_admission_observation_requested_quantity`; the others read as empty. The state hash adds what an empty log added (`src/source/pine_state_hash.cpp`). No kernel translation unit reads or writes a `market_admission_*` field; the kernel holds the reflection rows and nothing else. |
| `market_admission_review_present`, `market_admission_review_sequence`, `market_admission_review_checkpoint`, `market_admission_review_bar`, `market_admission_review_target_command`, `market_admission_sizing_revision_present`, `market_admission_sizing_revision_sequence`, `market_admission_sizing_revision_cause_fill`, `market_admission_sizing_revision_bar`, `market_admission_sizing_revision_target_command` | same reflection table: the journal's review receipt and sizing revision | **frozen by ruling** (§2.ii rows i and o), as the observation row. |
| `native request.security feed requires a parseable timeframe`, `native request.security feed requires bars and a positive count`, `native request.security feed timestamps must be strictly increasing` | `src/engine_aux_security.cpp` `set_native_security_feed` (`last_error` texts) | **retained**: the texts name the feature the frozen C export `strategy_set_native_security_feed` documents, and the prefix is pinned by `test_native_security_feed_l4d`. The store itself is the generic authoritative-feed mechanism. |
| `over_pyramiding_cap_at_placement`, `frozen_default_qty` | same reflection table (`src/pending_order_mirror.cpp`, `include/pineforge/pending_order_mirror.hpp`); read since the kernel vocabulary cleanup, whose vocabulary names the `strategy()` parameter words `pyramiding` and `default_qty` | **frozen by ruling** (§2.ii row i), as the rows above: two more field names of the append-only POD, whose names are the contract `strategy_pending_order_layout` publishes. `over_pyramiding_cap_at_placement` is deprecated, derived output only. `frozen_default_qty` reports the units calculated from cash or equity by the last call the order took. Both values are source-layer projections, and no kernel decision reads either field. |
| `__kernel_risk__` | `src/native_order_link.cpp` (`kNativeRiskLabel`); read since the wider vocabulary, which names every `__name__` label | **not residue** (rule 2): the ticket the kernel books its OWN risk flatten under, spelled so no host request id can collide with it. The mechanism is generic -- another venue's host reads the same ticket. The one Pine-adapter sentinel the archive carried, `__close__` (`internal::kClosePrefix`, zero readers), was deleted (`tests/test_f6_dead_kernel_members.cpp`). |
| `strategy_position_size`, `strategy_position_avg_price` | frozen `PF_API` exports (`src/c_abi.cpp`, `include/pineforge/pineforge.h`), pinned by `scripts/check_c_abi_runtime.py`; read since the wider vocabulary, which names the underscore spelling of every Pine `strategy.*` member | **retained**: frozen C ABI export names. The value is the kernel's own -- signed position units and their volume-weighted entry price -- and the spelling is the Pine built-in a porting consumer looks for, the vocabulary row of Section B ("the C ABI's documented vocabulary"). Renaming either is a C ABI break. |
| `strategy_initial_capital` | read-only scalar `PF_API` getter beside `strategy_current_equity` and `strategy_execution_contract` (`src/c_abi.cpp`, `include/pineforge/pineforge.h`), pinned by `scripts/check_c_abi_runtime.py` | **retained**: returns the capital the configured run uses, from the staged native specification or the engine's applied capital, with NaN for a null handle. Adds no kernel state. |
| `set_syminfo_mintick`, `set_syminfo_pointvalue`, `set_syminfo_session`, `set_syminfo_string`, `set_syminfo_timezone`, `set_syminfo_type`, `get_syminfo_metadata`, `get_syminfo_text`, `syminfo`, `syminfo_`, `syminfo_tz`, `strategy_set_syminfo_metadata`, `strategy_set_syminfo_mintick`, `strategy_set_syminfo_pointvalue`, `strategy_set_syminfo_session`, `strategy_set_syminfo_string`, `strategy_set_syminfo_timezone`, `strategy_set_syminfo_type` | `BacktestEngine`'s symbol-information ingress and members (`include/pineforge/engine.hpp`), the `syminfo` begin argument (`NativeBeginArgs`, `include/pineforge/native_host.hpp`; `include/pineforge/execution_consumer.hpp`), the `syminfo_tz` parameter of the calendar functions (`include/pineforge/session_time.hpp`) and the frozen C setters (`src/c_abi.cpp`, `include/pineforge/pineforge.h`); read since the wider vocabulary, which names `syminfo` | **retained**, the whole family on the terms of the `SymInfo` / `set_syminfo_metadata` row below: `syminfo` is the frozen ABI's word for instrument metadata, the kernel reads the values it carries (tick, point value, session, timezone, instrument type) and never a Pine name. The members are codegen ABI as well -- generated strategies read `syminfo_` (e.g. `syminfo_.timezone`), `get_syminfo_metadata` and `get_syminfo_text` -- so a rename is a C ABI break and a codegen change. |
| `strategy_add_syminfo_session_correction`, `strategy_add_syminfo_session_holiday` | C entry points in `src/c_abi.cpp` and `include/pineforge/pineforge.h` | **retained**: the C symbol metadata family carries the instrument's supplied local dates and session text. The kernel neither derives nor applies a trading calendar from these rows. |
| `strategy_set_syminfo_tick_table` | `PF_API` setter beside `strategy_set_syminfo_mintick` (`src/c_abi.cpp`, `include/pineforge/pineforge.h`), pinned by `scripts/check_c_abi_runtime.py` | **retained** (issue #1189, rule 2): installs or clears the instrument's generic price-banded tick table (`BacktestEngine::set_price_tick_table`), spelled in the `strategy_set_syminfo_*` C ABI family because `syminfo` is the C ABI's word for instrument metadata. The kernel reads numeric thresholds and ticks alone and never a Pine name; with no table installed every run is unchanged (rule 3). |
| `barstate_islast_` | a protected `BacktestEngine` member (`include/pineforge/engine.hpp`); read since the kernel vocabulary cleanup, whose vocabulary names `barstate` | **retained as codegen ABI**: the Pine language flag generated strategies read directly (`barstate.islast`; protected members of `BacktestEngine` are the codegen contract). Only the source host writes it (`source::PineStrategyHost`); no kernel translation unit reads or writes it. The three session flags this row also ruled when the kernel vocabulary cleanup wrote it -- `session_ismarket_`, `session_isfirstbar_`, `session_islastbar_` -- left the kernel class in the kernel session-day integration, inside the then-unshipped `engine_script_run_v18` layout (since advanced to `engine_script_run_v21`): they are `PineStrategyHost` members now, which generated code reaches unqualified as before, selected from the kernel's session-day facts (E26-7 below). | <!-- verified HEAD -->
| `pine_time`, `pine_time_close`, `pine_time_tradingday`, `pine_hour`, `pine_minute`, `pine_second`, `pine_dayofmonth`, `pine_dayofweek`, `pine_month`, `pine_year`, `pine_weekofyear`, `pine_session_ismarket`, `pine_session_ispremarket`, `pine_session_ispostmarket`, `PF_PINE_TIME_HAS_SYMINFO_TZ`, `PF_PINE_TIME_HAS_SESSION_DAY`, `pine_str_format`, `pine_str_format_time`, `pine_str_match`, `pine_str_split`, `pine_str_tostring`, `PineMatrix`, `PineGenericMatrix` | installed headers `include/pineforge/session_time.hpp`, `include/pineforge/str_utils.hpp`, `include/pineforge/matrix.hpp`, `include/pineforge/generic_matrix.hpp`; inline forwards and aliases, so no archive symbol | **retained as deprecated spellings for generated code** (design §2.ii h): each is an exact inline forward to, or alias of, a neutral primary (`timeframe_time`, `local_hour`, `session_ismarket`, `str_format`, `NumericMatrix`, `GenericMatrix<T>`, ...), and the two macros are the feature tests generated code compiles against. The codegen transpiler emits them (`pine_hour` alone in 66 corpus strategies), so dropping one is a codegen change. |
| `TradingDays` | `src/session_time.cpp`: a struct in the file's anonymous namespace (no installed header) whose `at` walks a chart's trading days -- the served daily feed's trade dates where the feed covers the day, then the symbol calendar's listed dates -- for `internal::TradingCalendarScope::trading_day_ms` and `internal::TradingPeriod::at`; the archive carries it as the file-local `nm` symbol of `at`. Read since the month grouping by trading dates (issue #1454), whose name the trade-date vocabulary (`tradingday`) matches | **not residue**: the venue's trading days, a market-calendar term the kernel's own calendar code uses beside `TradingCalendarScope` and `TradingPeriod`; no generated code, installed header or C ABI export reaches the struct, and no kernel decision reads a Pine name. A neutral spelling of the struct removes this row with the name. |
| `PineMap`, `PineMapBare`, `is_pine_map_key_v`, `is_pine_map_snapshot_value_v`, `PineMap key must be a Pine fundamental or enum type`, `PineMap ordered storage must support no-throw swap`, `PineMap index must support no-throw swap`, `PineMap::Snapshot supports primitive Pine values only;`, `pine_color`, `pine_drawing_error`, `pine_drawing_id_exhausted`, `pine_log_info`, `pine_log_warning`, `pine_log_error`, `pine_runtime_error` | installed headers `include/pineforge/map.hpp` (the type, the bare type alias, the key and snapshot value predicates and its four `static_assert` texts, each ruled by its exact words: until the documentation consistency checks a ruling of the bare word `Pine` covered them, and would have covered any new text naming the language), `include/pineforge/color.hpp`, `include/pineforge/drawing.hpp`, `include/pineforge/log.hpp`; header-only but for the three log functions, which the source layer compiles (`src/source/pine_log.cpp`), outside the kernel's compile closure, so no archive symbol | **retained**: the runtime of generated strategies, primary spellings with no neutral alias (the codegen transpiler emits `PineMap`, `pine_color`, `pine_log_*` and `pine_runtime_error`); `pine_drawing_id_exhausted` is the typed error, derived from `pine_drawing_error`, that a script reaches when the drawing ID domain is exhausted (run-failure code `pine_runtime_limit`, limit `drawing_ids`), and the drawing allocation diagnostics carry a status of the same name. No kernel translation unit includes these headers; the kernel profile installs them because its install rule ships all of `include/pineforge` but `source/` and `compat/`. A neutral spelling, or a move under `source/`, is a codegen change and an open decision (the third review, GAP-15). |
| `line.get_price requires xloc.bar_index`, `matrix.reshape: dimension overflow`, `matrix.new: negative dimensions`, `matrix.new: no-init overload requires default-constructible T`, `matrix.get: row index out of range`, `matrix.get: column index out of range`, `matrix.set: row index out of range`, `matrix.set: column index out of range`, `matrix.row: row index out of range`, `matrix.col: column index out of range`, `matrix.row_ref: row index out of range`, `matrix.add_row: row index out of range`, `matrix.add_row: values size must equal columns()`, `matrix.add_col: column index out of range`, `matrix.add_col: values size must equal rows()`, `matrix.remove_row: row index out of range`, `matrix.remove_col: column index out of range`, `matrix.swap_rows: row index out of range`, `matrix.swap_columns: column index out of range`, `matrix.submatrix: row index out of range`, `matrix.submatrix: column index out of range`, `matrix.submatrix: from_row must be <= to_row`, `matrix.submatrix: from_col must be <= to_col`, `matrix.transpose: requires default-constructible element type`, `matrix.concat: row count mismatch`, `matrix.concat: column count mismatch`, `matrix.reshape: requires default-constructible element type`, `matrix.sort: requires int, int64_t, bool, or std::string element type`, `matrix.sort: not supported on bool element type`, `map.size: result exceeds int64 range` | the argument-check texts of the installed generated-code runtime: `include/pineforge/generic_matrix.hpp` (`GenericMatrix<T>` and `NumericMatrix`, the Pine `matrix.*` built-ins), `include/pineforge/map.hpp` (`PineMap::size`) and `include/pineforge/drawing.hpp` (the line-price lookup); header-only, outside the kernel's compile closure, so no archive symbol; read since the documentation consistency checks, whose vocabulary reads Pine's dotted namespaces | **retained**, on the terms of the row above: each text names the Pine built-in whose argument check failed (`matrix.get`, `map.size`, `line.get_price`), the name a script's author wrote, and is thrown only inside a generated strategy. No kernel translation unit includes these headers, and the gate holds the texts out of the archive and the kernel's own literals. Rewording one is a runtime-diagnostic change for generated code, part of the GAP-15 decision above. |
| `matrix.cols() == matrix.rows()` | the `eigen_assert` text of Eigen's eigenvalue solvers (`Eigen/src/Eigenvalues/RealSchur.h`, `ComplexSchur.h`, `SelfAdjointEigenSolver.h`), which `src/matrix.cpp` instantiates. An `assert` compiles in only when `NDEBUG` is off -- the debug and sanitizers profiles -- so the text is absent under NDEBUG and no release archive carries it | **not residue**: `matrix` is Eigen's parameter, not Pine's `matrix.` namespace, and the kernel does not write the text. It is ruled by its exact words so that the dotted-namespace vocabulary (the documentation consistency checks) keeps reading every other text of a debug archive; the first sanitizers run of that vocabulary found it (a maintainers' remote run). |
| `pine_array_error`, `pine_invalid_argument`, `pine_map_capacity_exceeded`, `pine_matrix_error`, `pine_na_reference`, `pine_runtime_limit`, `pine_string_error`, `pine_timezone_error`, `syminfo_unreadable` | run-failure code names of the catalog `docker/run_failure_codes.json` (schema `pineforge-run-failure-catalog/v1`): the `RunFailureCode` enumerators of the installed `include/pineforge/run_failure_codes.hpp`, and the name table of `src/run_failure_registry.inc`, which the kernel translation unit `src/run_failure.cpp` compiles; both are generated from the catalog (`scripts/check_run_failure_codes.py --write-registry`) | **retained as the public run-failure wire vocabulary (`docker/run_failure_codes.json`)**: the strings `strategy_get_last_error_code` answers. A published code is never renamed, removed or reused: `scripts/check_run_failure_codes.py` holds the catalog against the newest release tag's, and `scripts/gen_run_failure_catalog_diff.py` publishes each release's changes. Each name states the failure in the terms of the script that caused it -- a Pine array, matrix or string built-in, a map capacity limit, a na reference, a Pine runtime limit, an unreadable `syminfo` description, a timezone argument the calendar does not accept -- so a consumer classifies and localizes it without parsing the English. The kernel decides nothing by them: the registry validates a raised code and its arguments, and the getters read them back. |
| `Invalid regex pattern in the 'str.match' function.` | `src/str_match.cpp`: the text `str_match` passes to the `pine_string_error` stop (reason `invalid_regex_pattern`) when the regular-expression library rejects a pattern, syntax it does not support included; the engine puts its bar prefix before it at run time | **retained**: TradingView's own message for an invalid pattern, byte for byte, so that a script's author reads the same words on both platforms and the run stops with them instead of continuing on an empty string; the text is the catalog's closed English text of `pine_string_error` for that reason (`docker/run_failure_codes.json` and its generated tables) and the kernel decides nothing by it. A neutral spelling is a failure-catalog change and an open decision. |
| `str.format`, `str.format_time`, `` Invalid `format` value for the str.format_time() function: ` `` | `src/str_utils.cpp`: `format_values` passes `str.format` to `invalid_format` for unmatched braces or a bad argument number (`unparseable`) or an incompatible type (`unsupported_combination`); `time_format_pattern` passes `str.format_time` and the message prefix for an unmatched quote or an unknown letter (`unparseable`). Both raise `pine_invalid_argument`. | **retained**: the function name is the one the script calls and the message is what its author reads. No order, fill, money or hash code reads these texts. |
| `Philippine Standard Time` | `src/timezone_names.hpp`: the full name of `Asia/Manila` in the table of time zone names that `str_format_time` writes for the letter `z` | **retained**: the zone's own English name, as recorded from the platform. The letters inside its first word name no language, and no order, fill, money or hash code reads the table. |
| `request.security`, `request.security_lower_tf`, `matrix.new`, `matrix.get`, `matrix.set`, `matrix.row`, `matrix.col`, `matrix.add_row`, `matrix.add_col`, `matrix.remove_row`, `matrix.remove_col`, `matrix.swap_rows`, `matrix.swap_columns`, `matrix.submatrix`, `matrix.concat`, `matrix.reshape`, `matrix.restore`, `matrix.inv`, `matrix.eigenvalues`, `matrix.rank`, `matrix.rank: column index out of range`, `matrix.sort`, `matrix.mult`, `matrix.diff`, `matrix.sum`, `matrix.elements_count: total exceeds int range`, `matrix.eigenvectors`, `ta.pivot_point_levels`, `max_bars_back`, `nested_heikinashi_request`, `stream_calc_on_order_fills`, `fx_series_calc_on_order_fills`, `syminfo_not_object`, `syminfo_mintick_invalid` | argument values of the same catalog: the closed lists of `other_symbol_request` and `request_timeframe_invalid` (`function`, `api`), `pine_matrix_error` (`function`), `pine_runtime_limit` (`limit`), `request_unsupported` and `symbol_feeds_refused` (`reason`) and `run_mode_unsupported` (`feature`), in the value table of `src/run_failure_registry.inc`; the argument literals in `src/matrix.cpp` and `include/pineforge/generic_matrix.hpp`; and the function name `src/run_failure.cpp` writes for the pivot checks in `src/ta_misc.cpp` | **retained as the public run-failure wire vocabulary (`docker/run_failure_codes.json`)**: the values `strategy_get_last_error_args` answers, each the built-in, option, limit or reason a failure names, in the terms the catalog publishes. A closed list's value is never renamed or removed, and the registry turns a value outside its list into `engine_invariant`, so neither a script nor a typo mints one; an identifier value (`ta.pivot_point_levels`) is the built-in's own name. |
| `pine_no_data_stop`, `pine_other_symbol_stop`, `pine_array_stop`, `pine_collection_stop`, `pine_na_stop`, `pine_limit_stop`, `pine_unsupported_stop`, `pine_engine_invariant`, `pine_source`, `line.get_price` | the installed header `include/pineforge/run_failure.hpp`: the `[[noreturn]]` helpers of the codegen contract `PINEFORGE_HAS_RUN_FAILURE_CODES_V1`, with their bodies in `src/run_failure.cpp`, so their symbols are in the archive although no kernel unit calls one; the argument kind `RunFailureArgKind::pine_source` (the catalog's kind for source text the transpiler emitted as a literal), an enumerator and no symbol; and the `function` literal of the line-price check in `include/pineforge/drawing.hpp`, outside the kernel's compile closure and so not in the archive | **retained as the public run-failure wire vocabulary (`docker/run_failure_codes.json`)**: the codegen's half of the channel, beside `pine_runtime_error` (the `PineMap` row above). Each helper hardwires one code of the catalog and takes only the literals the transpiler emits, so a generated stop carries its code while the kernel knows no Pine; `pine_source` is a catalog kind and `line.get_price` an argument value, as in the two rows above. A neutral spelling of the helpers is a codegen change, the GAP-15 decision the `PineMap` row records. |
| `pine_string_stop` | the installed header `include/pineforge/run_failure.hpp`: the `[[noreturn]]` helper of the string stop, one of the codegen contract helpers described above; the kernel's two regular-expression stop helpers in `src/str_match.cpp` call it for an invalid or over-limit `str.match` pattern | **retained as the public run-failure wire vocabulary (`docker/run_failure_codes.json`)**: the codegen's half of the channel for `pine_string_error`, beside the helpers in the `pine_no_data_stop` row. The engine's own route and the generated route raise the same stop with the same codes, and it hardwires its code like the others. It is a helper that a kernel unit calls, which is why it has a row of its own. A neutral spelling of the helper is a codegen change, the GAP-15 decision the `PineMap` row records. |
| `pine_timezone_stop` | the installed header `include/pineforge/run_failure.hpp`: the `[[noreturn]]` helper of the timezone stop, under its own macro `PINEFORGE_HAS_TIMEZONE_STOP_V1`; the kernel's `resolve_script_timezone` (`src/timezone.cpp`) calls it for a script zone the calendar does not accept | **retained as the public run-failure wire vocabulary (`docker/run_failure_codes.json`)**: the codegen's half of the channel for `pine_timezone_error`, beside the helpers of the row above. The engine's own route and the generated route raise the same stop, which puts the engine's bar prefix before the English it is given. Its `zone` is the timezone string the script computed, not a literal, and, like `pine_string_stop` above, a kernel unit calls it, which is why it has a row of its own. A neutral spelling of the helper is a codegen change, the GAP-15 decision the `PineMap` row records. |

Names the vocabulary does not match but the audits named, with their rulings:

| name | where | ruling |
|---|---|---|
| the W/M-from-dailies partition and trade-date rule | `src/engine_aux_security.cpp` | **retained as the generic contract** (design §2.iv item 6, §2.ii row s): a feed is the venue's own bars of one timeframe; its stamps are the period partition, a coarser calendar period without its own feed is the aggregate of the finest installed calendar feed, and the policy knob is installing the feed or not. TradingView pins are the calibration evidence, not the mechanism. |
| `session_template_knows_early_close` (`"forex"` / `"cfd"` / `"crypto"`) | `src/engine_security.cpp` | **a value of the run**, and the accessor is removed with its last caller: a run's series go by the instrument's class on a day that ends early, as the page says. Round the clock a day, week or month with bars of its own waits for every class where `NativeRunSpec::series_on_chart_grid` is on, as in every compiled strategy's run. |
| `is_fixed_intraday_minute_tf`, `supports_lower_tf_emulation`, `synthesize_lower_tf_bars` | `src/engine_lower_tf.cpp` | **retained as generic primitives** (§2.ii row r): a timeframe parser, an integer ratio and evenly sampled sub-bars, pinned by kernel-only tests; the merge-flag rule that used to throw TradingView's sentence from this TU moved to the source evaluator. |
| `inputs_`, `get_input_*`, `syminfo_metadata_`, `set_syminfo_metadata`, `enum class QtyType`, `SymInfo` | `include/pineforge/engine.hpp` | **retained**: the run-time ingress the frozen C ABI exposes (`strategy_set_input*`, `strategy_set_syminfo_*`). Their comments explain the vocabulary; no kernel decision reads a Pine name. |
| `[pineforge] WARNING: …`, `on_margin_call` | `src/session_time.cpp`, `native_c_api.h` | not residue: the project's own name and a broker term. |
| `legacy_tolerance`, `NativeLegacyTolerance`, `LegacyTolerant`, `native_legacy_tolerance_enabled` | `NativeRunSpec` belongs to `native_run_spec_v4` (`include/pineforge/native_run_spec.hpp:22`). Its `legacy_tolerance` member still has type `NativeFeedTolerance` (`legacy_tolerance` `include/pineforge/native_run_spec.hpp:556`). The C extension calls it `feed_tolerance` (`include/pineforge/native_c_api.h:2259`). | **Retained for the native C++ ABI.** The policy controls which prices a feed accepts (`legacy_tolerance` `src/market_driver.cpp:32-38`). The spec digest includes `legacy_tolerance` (`src/native_execution_consumer.cpp:981`). `scripts/check_native_cpp_versions.py` pins both the member and the digest operation. |
| `declare_outputs`, `output_run_begin`, `output_bar`, `output_value`, `output_event`, `output_constant`, `outputs_enabled_`; the readers `outputs_declared`, `set_outputs_enabled`, `output_series_count`, `output_bars_len`, `output_bar_times_copy`, `output_series_copy`, `output_events_len`, `output_event_at`, `output_events_clear`, `output_constants_count`, `output_constant_value` and their element type `OutputEvent` | `include/pineforge/engine.hpp`, `src/engine_report.cpp` | **retained as codegen ABI, generic reporting**: named slots of doubles kept per bar, doubles kept once per run, and events with an optional text, one row per bar the host publishes (`docs/outputs.md`). The writers are protected (the codegen ABI and the BASE-CLASS SEAMS rows of `native_c_api.h`); the public readers and `OutputEvent` serve the `strategy_outputs_*` C exports only. No matching, fill, margin, sizing or report decision reads them; they sit outside both hashed regions and stay off until a caller enables them. What a slot, an output or a constant means lives in the manifest the generated module exports, not in the kernel. |

Kernel state the adapter sets — the mechanism rulings. The vocabulary gate cannot see a
mechanism, so a ruling below is held by reading. Since the documentation consistency checks,
`scripts/check_kernel_seam_rows.py` holds the inventory: it fails when a kernel `virtual source_*`
seam, a `BacktestEngine` member the source layer writes, or a field of the kernel's `Trade` /
`PyramidEntry` rows the source layer writes is not named in the first cell of a table row of
this document. A row-struct field counts only spelled qualified (`Trade::time`), because its bare
name is usually a plain word. The same script also holds a row's two excursion fields, `max_runup`
and `max_drawdown`, to their writers. Its `EXCURSION_WRITERS` table names the functions per row
struct (one for a `PyramidEntry`, two for a `Trade`), and the script fails on a write of either
field through one of the kernel's rows in any other function of the source layer, in the write
forms its docstring names (an assignment, a compound assignment, a suffix increment or
decrement); the same docstring lists the forms it does not read. A field name alone cannot
distinguish the booking function from another writer in the same file. The fourth audit found these gaps
(the fourth review X10):

| kernel state | who writes it | ruling |
|---|---|---|
| `account_fx_identity_` | `PineStrategyHost::prepare_native_begin` sets it when installed FX could change accounting and the compiled account resolves to the chart's quote currency. | The kernel books amounts in quote units while this flag is set. The broker-state hash then folds the mode, the retained scalar and the dated rates. A native host leaves the flag off and supplies its conversion through the run spec. |
| a replacement that keeps its handle or carries a book binding -- `ReplaceOptions::keep_handle` / `keep_binding`, and the definition's `priority` and `kept_binding` beside them (`include/pineforge/native_order.hpp`); the book held in priority order with a re-priced row's alias (`WorkingRequestCore`, `src/native_order.cpp`) | any C++ host, per replace command (`NativeStrategyHost::replace(handle, request, options)`); the Pine adapter sets `keep_binding` on every re-issue (`PineExecutionAdapter::submit_or_replace`), and `keep_handle` only to put the buy limits an opening price reached behind that price's market orders (`PineExecutionAdapter::order_open_marketable_limit_entries`); no C spelling | **generic, opt-in** (the handle-preserving reissue change). Rule 2 (a), mechanism: re-pricing a working order in place and keeping a close bound to an unchanged position are venue-neutral order-management facts, spelled with no platform word. `keep_handle` keeps the predecessor's handle, lineage, dependents and a trail's arm ordinal, and ranks the request by a priority number taken from the incarnation counter (the number a plain successor would have taken), so ties order a re-priced request newest and `issued()` never sees an incarnation twice; `keep_binding` binds at the next point, unrecorded, to the very book close the `CloseBoundEvent` would have installed and takes that event's ordinal, and binds as a plain successor when the book moved. Rule 2 (b), knob: none -- a host names the option per command; a replace without options is the plain replace, value for value. Pinned by `tests/test_native_handle_stable_replace.cpp` (kernel-only: plain vs each option set over randomized scripts, direct and staged paths) and `tests/test_adapter_live_state_equivalence.cpp` (`--reissue-binding`: the Pine battery carrying vs plain). |
| `ta::ema_na_warmup_flag()` — the calling thread's ambient default for `ta::EmaSeeding`, `false` = `FirstValue`, `true` = `SimpleAverage` (`include/pineforge/ta.hpp`, `src/ta_moving_averages.cpp`; held in the thread's runtime block, `src/runtime_ambient.hpp` -- the thread's own, or the running pump's while one runs, the per-pump state cache) | source-layer scopes set the seed for chart calculations (a full lookback) and requested calculations (a full lookback, also for timeframes chosen per bar); the adapter supplies the same choice to a kernel-routed request | **retained as a generic ambient indicator option** (the generic replacement design). An EMA seeds from its first finite input or from the simple average of its first `length` inputs; both are textbook, and the kernel names them per instance (`EMA(length, EmaSeeding)`), which is a bare host's spelling and touches no global. The ambient default is what an instance that names no seeding latches on its first `compute()`: a per-thread default for a per-computation option, the shape of a floating-point rounding mode, and the only zero-wiring way to seed every instance of one evaluation context when the generated strategy constructs its own `ta::EMA` members (so relocating it into the source layer would take a codegen change). The adapter uses it the way any host may; the kernel's spelling and comments carry no TradingView vocabulary. The accessor's name is kept: `na` is the kernel's own NaN spelling and nine CHECK texts of `test_chart_ema_na_warmup_l4d` spell it. **Ruled non-state (the kernel vocabulary cleanup), so no identity folds it.** Nothing that identifies a run reads the flag -- not the broker-state hash, not the continuation digest, not a per-bar record -- and outside those scopes it is always the process default `false`, because each scope restores the previous value on exit, unwinding included: between two host calls, where a stream continues, there is no value to carry. Its one reader, `EMA::compute()`, copies it once into the instance's own `na_warmup_` (`warmup_latched_`), which is state of that indicator instance, owned by the script that constructed it exactly as the recursion's running value is, and which a continued stream keeps -- already latched. The requested data window is folded into the source hash when requests are present; the ambient setting itself has no continuation state. Pinned by the ambient-default cases of `tests/test_ta_na_source_rules.cpp` (G7, kernel-only) and by `test_chart_ema_na_warmup_l4d`. |
| `skip_entry_bar_high` / `skip_entry_bar_low` — one physical lot's entry-bar excursion mask (`PyramidEntry`, `include/pineforge/engine.hpp`): the end of the lot's entry bar the modeled path had already reached before that lot's own opening fill, folded into the run hash (`src/engine_state_hash.cpp`) and handed back to the excursion provider on the closing row's `ClosedLotExcursionFacts` | **no host, since the detached-comment and mask cleanup.** The provider of the lot's excursion (`owns_lot_excursions`; the Pine host was one, RULING A48, until the adapter state consolidation) declares where its fill sat — `declare_opened_lot_entry_bar_mask` with `OpenedLotFillPoint::OnPath` or `::AfterPath` — and the kernel derives both flags from the bar's own path, walked in the leg order the run declares (`NativeExecutionConsumer::path_high_first`, `first_touch_position`; the next row). A C host declares through `strategy_native_declare_opened_lot_entry_bar_mask_v1` (the request validation change), legal inside `on_applied` alone. The source adapter's two former writer sites in `PineStrategyHost::on_native_applied` are two calls; nothing outside the kernel assigns a lot's flags | **retained as the entry-side half of RULING A48** (the detached-comment and mask cleanup). It is generic under rule 2: what the declaration carries is where a fill sat on a bar, which any venue's host can answer, and the platform-specific half — which of ITS orders is a priced entry — stays in the adapter that knows it. It is not a knob under rule 2b: the leg order and the first-touch position are decisions the run has already made, in the matcher and in the closing row, and a host that wants the leg order stated says so once through `NativeRunSpec::path_order`, and since the declared-path mask correction the seam derives the mask under exactly that declared order (until then it read the open-proximity rule whatever the run declared). Pinned by `tests/test_e6_entry_bar_mask_declaration.cpp` (kernel-only) and the private test `test_l10d_entry_bar_excursion_masks` (the adapter's rows). **Removable at the next epoch, and only then:** the two booleans are durable lot state folded into the run hash, inside a POD the settlement ABI fixes, so dropping them moves the hash stream and a layout. The mechanism that replaces them needs no kernel storage — the excursion provider already keys its own tables by `entry_incarnation`, so it can keep the mask beside them and pass it in the facts it receives — and the kernel's own second reader of the pair is gone: the fold behind `preceding_exit_path_prefix` had no writer anywhere in the tree, so the dead-path cleanup deleted the branch and the member (`tests/test_e10_dead_path_prefix.cpp`). The pair is now read only where it is handed to the excursion provider. |
| the leg order under which `declare_opened_lot_entry_bar_mask` derives a lot's entry-bar mask | nothing new: the run's `NativeRunSpec::path_order`, declared once before the run, by a C++ host in the spec, by a C host in the spec extension's feed-policy block, and by the Pine adapter from its embedder's `set_path_order` / `strategy_set_path_order` (`PineStrategyHost` projects it at begin) | **the order the matcher walks** (the declared-path mask correction, rule 2). The seam asks the consumer (`NativeExecutionConsumer::path_high_first`: the declared order, the open-proximity rule under `Auto`, the resolution `deliver_confirmed_script` walks) and finds the fill's first touch on that same walk. Until the declared-path mask correction it read `internal::bar_path_uses_high_first`, whose thread-local override only `NativePathOrderScope` installed (both deleted in the optional-hook and quiet-point changes), around the intrabar sampler alone and never around a host callback, so every declared order got the open-proximity mask: the low-first bar O100 H110 L99 C105 with an `OnPath` fill at 105 gave (high, low) = (0, 1) under all three orders, where the HIGH_FIRST walk reaches 105 on its first leg and masks nothing. The ruling: the mask is derived from the same path order the matcher walks. The run already made that decision through `path_order`, so this is not a knob; it is the existing choice applied consistently. Consequence: a run under a forced order now gets different masks, and so different provider excursions. Codegen declares no order, and the adapter declares one only when its embedder calls `set_path_order` (in this repository only `scripts/run_strategy.py --path-order`, which `run_corpus.sh` never passes and no `runtime_overrides` key carries), so the corpus runs `Auto` and stays byte-identical by construction, and the wave-D population sweep judges any forced-order probe. Pinned by the forced-order rows of `tests/test_e6_entry_bar_mask_declaration.cpp` and of the entry-bar mask scenario of `tests/test_native_c_api.c`. |
| the latched continuation — `BacktestEngine::last_script_continuation_hash_` / `last_script_continuation_valid_` (`include/pineforge/engine.hpp`), the continuation a run's final `broker_state_hash()` folds | the Pine host at its last script point (`PineStrategyHost::capture_script_continuation_hash`: the last batch bar, each leftover input of an aggregated chart, every realtime bar); the consumer at every `KernelRecorded` report point (`record_script_report_point`); `BacktestEngine::reset_run_state` clears it at every begin | **taken at once** (the v19 live-state hash change, reverting the deferred continuation capture's view). Rule 2 (a), mechanism: any host that latches its continuation latches it the same way, and nothing in it knows Pine. Rule 2 (b), knob: none. The deferred continuation capture latched a view -- the fold's bytes, the command history's and the driver log's digests left as holes at the logs' lengths, folded on first read -- because the v18 fold was those two logs, about a fifth of a Pine run. The v19 fold is the consumer's live state alone, so a view records as many words as the fold mixes and saves nothing a reader does not pay back; the view, its recording sink and the `defer_continuation_views` switch are deleted, and every value is the one the view answered. Pinned by `tests/test_native_continuation_view.cpp` (kernel-only) and `tests/test_adapter_continuation_view.cpp`, re-pinned once for v19 and unmoved by the revert. **The consumer's own points are kept for a reader again**: a `KernelRecorded` run makes one a bar and mostly nobody reads it. A point copies the consumer's own values, leaves alone each part whose owner's count stands still, and holds a waiting request by its counted pointer. `script_hash` spells the words from these and mixes them for the first reader. While the run lasts the member holds a mark that stands for them; when it ends, the value. |
| the engine fields a run projects from its spec — the capital, point value, FX scalar and curve, tick, commission and the instrument and zone strings, compared with the applied spec (`NativeExecutionConsumer::PumpScope`, `check_projection`, `src/native_execution_consumer.hpp`) | the kernel, once, when a run begins; no host writes them -- the Pine adapter declares every one through the spec, and a write by any host is outside the contract, which forbids writing protected engine fields | **compared per pump** (the projection witness change): at run begin, before every in-callback execution (`execute_current`, whose own precondition it is), and at the two ends of every pump -- a batch before its first input and after its last, a stream at each public input -- where it was compared at every callback and policy-hook boundary. Rule 2 (a), mechanism: a check cadence of the kernel's own, identical for every host, with no platform branch. Rule 2 (b), knob: none -- no spec field or hook chooses it. What moves, for a host that writes a projected field inside a pump and only for it: the failure latches at the pump's end with the pump's operation (`Input` or `Stream`) and ordinal 0, and the run goes on with the configuration it wrote until then, fills and notifications included. Pinned by `tests/test_native_projection_witness.cpp` (every projected field against every hook, re-harvested to the pump-boundary outcome), `tests/test_native_fx_activation.cpp` and `tests/test_native_current_execution.cpp`. |
| the closed rows in `BacktestEngine::trades_` under `pineforge-broker-state/v22` (`closed_rows_digest` `src/engine_state_hash.cpp:157-158`) | The kernel books rows in order. A host may amend a row during its applied notification. After that, it reports the first changed row through `native_closed_rows_amended` (`include/pineforge/native_host.hpp:1342`). | **A row is final when its applied notification returns.** The consumer carries a digest of the final rows and folds pending rows into the current answer (`closed_rows_digest` `src/native_execution_consumer.cpp:14701-14710`). `fold_closed_row` hashes entry and exit times and prices, quantity and profit or loss. If a separate sample differs from the booked extreme, the digest also includes the pair of extremes, using the booked value for a missing sample (`fold_closed_row` `src/native_execution_consumer.cpp:14651-14667`). |
| the event record a run keeps — `NativeRunSpec::event_retention` (`include/pineforge/native_run_spec.hpp`), the journal window (`WorkingRequestCore::retire_history`, `include/pineforge/native_order.hpp`; `NativeExecutionConsumer::retire_journal`, `src/native_execution_consumer.cpp`) and the reader's acknowledgement (`NativeStrategyHost::native_acknowledge_events`, `native_event_window_start`, `include/pineforge/native_host.hpp`) | the host declares a retention in its spec and acknowledges what it has read; the Pine host uses `Window`, acknowledges zero at run begin, acknowledges each applied event by its ordinal after handling it and, when a script bar ends with more than 1,024 rows or with a row in the journal's work file, acknowledges them all; the kernel retires at every script-bar boundary, but no row above an order reader's mark | **a reporting policy with a reader acknowledgement** (the bounded event journal). Rule 2 (a), mechanism: what a run keeps of its own event record, and a reader telling the kernel what it has consumed, the same for every host; the kernel never retires an event its own live state reads (a queued applied notification, a live deferred group-adjustment chain), and what the journal used to answer beyond that is state (next row). Rule 2 (b), knob: a spec field with no TradingView meaning -- `Window`, `Commands`, `Full` -- folded into the spec digest only off the default; a C caller that does not send the word keeps `Full`, the record its layout was published with. Pinned by `tests/test_native_event_retention.cpp` (kernel-only: `Full` row for row against the pre-window record, the window and the acknowledgement's edges, and the same books booking the same trades with the window closing at every driver point) and `check_event_retention` of `tests/test_native_c_api.c`. |
| what the journal window made state — `RequestDefinition::root`, the order core's chain index (the issued incarnations and each replace successor's root) and `TrailTrack` / `TrailActive::activation_ordinal` (`include/pineforge/native_order.hpp`) | the core, at the replace that creates a successor and at a trail's arm | **kernel state, folded into the continuation** (the bounded event journal). Rule 2 (a), mechanism: the facts a cohort command and `trail_state()` read about requests the journal no longer holds, kept as the kernel's own tables for every host. Rule 2 (b), knob: none. They fold where they exist -- a successor's root once at its replace, an arm ordinal where a trail armed -- which moved the pinned values of runs that replace or arm a trail (re-pinned once, each marked); every answer is the one the journal scan gave. Pinned by `tests/test_native_journal_window.cpp` (kernel-only: the chain index against a journal oracle over randomized command streams, a trail's arm ordinal after its event retired) and `tests/test_native_event_retention.cpp` (a trail and a margin receipt read back after the window retired their events). |
| the refusals of a quantity at its turn and their outcome -- `execution::Status::UnrepresentableQuantity` from the order machine's look at the lots (`src/order_machine.cpp`, `src/native_order_link.cpp`) and from the count of the book behind the fill (`src/native_execution_consumer.cpp`, `src/engine_execution.cpp`), which `NativeExecutionConsumer::consume_matched_request` answers as `MatchRejectReason::UnrepresentableQuantity` (`include/pineforge/native_order.hpp`; C `PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY`); the quantity grid's own quantities (a `Reduce` of a FIFO boundary of its scope, measured at submit, what it settles held at its candidate to the grid, a boundary of the scope as it stands or at least its held total, and a `ScopeFraction` whose product is its gross scope's held total, unfloored -- each for a request that settles in one fill); and the opt-in `NativeRunSpec::quantity_tolerance` | any host, by the quantities it requests and, for the tolerance, in its spec (C: the tail of `pf_native_run_spec_ext_v1`); a Pine script's book counts whole steps of its symbol, and a script declares no tolerance (next section) | **a typed refusal of the request, the book's own quantities on the grid, and an opt-in tolerance** (the representable-quantity refusal change, the maintainer ruling of audit X1). Rule 2 (a), mechanism: binary64 bookkeeping is venue-neutral -- a host of any venue meets the same absorbed quantities, gets the same terminal typed outcome for the one request, and keeps its run; the grid admits the quantities a host chooses and the book's own sizes the same way for every venue; the tolerance is data, a spec value with no platform branch. Rule 2 (b), knob: the refusal is none -- it replaces a whole-run `SettlementFailure` (code 6, discriminator 5) no host could want, and a request that settles exactly settles as before, bit for bit; the tolerance is a knob, but not for a decision the run has already made another way: absent, the walk is exact and the spec digest is the one it had before the field (pinned from 91d65ad6), so no existing run faces a hash-visible choice. What moved: runs that stopped on such a request now complete with its refusal (the two point-budget rows of `tests/test_native_resting_acceptance.cpp` and `tests/test_native_resting_replay_contract.cpp` pinned the old run failure and now pin the refusal); on a quantity grid a whole-scope fraction and a boundary `Reduce` that were floored or `OffGrid` now settle -- 48 of the fourth review's 3,091 previously clean battery scenarios, each one where one of the two rules fired, and no other. Pinned by `tests/test_native_unrepresentable_refusal.cpp` and `tests/test_native_quantity_tolerance.cpp` (kernel-only), `check_unrepresentable_quantity` of `tests/test_native_c_api.c`, and the genuine-* cases of `tests/test_native_partial_close_split.cpp` and `tests/test_native_exact_sum_close.cpp`. |
| an OCA-Reduce sibling's deduction binary64 cannot take -- at most half an ulp of what it is taken from, so that fl(units - d) is the units again -- absorbed where the request core deducts a member's fill (`absorbed_deduction`, `pending_sum` and `absorbed_pending_delta` in `src/native_order.cpp`, read by `WorkingRequestCore::apply_group_effect` and by `apply_terms`), and recorded as a `ReservationReducedEvent` with `actual_deduction` 0, a `DeferredGroupAdjustmentEvent` with `deferred_delta` 0 that joins no chain, or a `TermsResolvedEvent` with `effective_deduction` 0 beside a positive `pending_total` (`include/pineforge/native_order.hpp`; C: `closed_units` 0 on a `PF_NATIVE_EVENT_RESERVATION_REDUCED` or `PF_NATIVE_EVENT_DEFERRED_GROUP` row) | any host, by the OCA-Reduce groups it submits (C: `PF_NATIVE_GROUP_REDUCE`), and the Pine adapter by the `strategy.oca.reduce` groups it maps (`PineExecutionAdapter::group_for`, `src/source/pine_adapter.cpp`) | **absorbed as a no-op** (the absorbed-deduction rule, the maintainer ruling on the representable-quantity refusal change's finding 2). Rule 2 (a), mechanism: binary64 bookkeeping is venue-neutral -- a deduction too small to move the sibling's remaining units (or its outstanding total) leaves them where binary64 subtraction puts them, unchanged, for a host of any venue, and the member's fill stands; an outstanding total below half an ulp of a later fill rounds into it, as the addition does. Rule 2 (b), knob: none -- it replaces a whole-run `SettlementFailure` (code 6, discriminator 7, after the fill was booked) that no host could want, a deduction binary64 can take is taken as before, bit for bit, and only an outstanding total that overflows binary64 still fails the run with that discriminator. What moved: runs that stopped on such a deduction now complete -- the representable-quantity refusal change's p5b probe on the C++ and the C host, and the 914 of the 3,000 runs of the seeded OCA-Reduce battery that stopped on f1af50dc -- and the rows that pinned the old contract now pin the absorption (the G5 rows of `tests/test_native_resting_acceptance.cpp` and `tests/test_native_resting_replay_contract.cpp`, `checked_reservation_arithmetic` of `tests/test_native_order_resting_core.cpp`, A-T4d of `tests/test_native_execution_terms.cpp`, `numeric_absorption_and_chain_authentication` of `tests/test_native_order_terms_core.cpp`); the overflow rows still pin the failure. No completed run's deductions move -- each was one binary64 could take -- and `inspect_current_execution`, which threw `std::overflow_error` for a host-sized request whose outstanding total its units absorb, now answers it. Pinned by `tests/test_native_group_absorption.cpp` (kernel-only) and `check_reservation_absorbed` of `tests/test_native_c_api.c`. |
| the order of one cause's group-effect receipts -- the queue order, which a `ReplaceOptions::keep_handle` re-price parts from incarnation order: `apply_group_effect` refuses only a cause older than the newest receipt's (`src/native_order.cpp`; `WorkingRequestCore::group_effect_receipt`, `include/pineforge/native_order.hpp`) | any C++ host that re-prices a group member with `keep_handle` and then fills a sibling (`NativeStrategyHost::replace(handle, request, options)`; no C spelling, the C replace takes no options); the Pine adapter only when a buy limit an opening price reached, which it re-prices with `keep_handle` (`PineExecutionAdapter::order_open_marketable_limit_entries`), is a group member | **generic: a drain applies a group's effect in queue order, whatever the handles' numbers** (the stable group-recipient ordering, the absorbed-deduction rule's finding 1). Rule 2 (a), mechanism: which live siblings a member's fill reaches, and in what order, is the book's own queue for a host of any venue, and the receipts are that drain's record, in the order it applied them; a request re-priced with its handle kept is reached where a plain replace's successor is, so the two runs record one timeline, as the handle-preserving reissue change's contract already said. Rule 2 (b), knob: none -- it replaces a whole-run `Contract` failure (code 2, discriminator 1, `CoreFailure::InvalidCause`, after the member's fill was booked) that no host could want: the receipt check held one cause's receipts to incarnation order, and the re-priced member, drained behind a younger sibling, was refused; a cause older than the newest receipt's is still refused. What moved: runs that stopped on such a drain now complete -- the absorbed-deduction rule's `probe_keep_handle_oca`, staged and direct, under `Cancel` and `Reduce`, and all 180 runs of the seeded battery under a keep_handle option set (of its 360), which stopped on 2a03c658 -- each recording the plain replace's run event for event. No completed run moves and no hash value moved: a completed run's receipts were already in incarnation order within each cause (the representable-quantity refusal change and the absorbed-deduction rule batteries' per-run hashes unchanged; corpus parity unchanged by construction, the Pine adapter then never setting `keep_handle`). Pinned by `tests/test_native_group_keep_handle.cpp` (kernel-only). |
| a request on a quantity grid whose outstanding group deduction its units absorb -- it settles them all in one fill (`settles_held_balance`, `src/native_execution_consumer.cpp`, which asks `internal::balance_after` whether the outstanding total takes any), so a whole-scope `ScopeFraction` resolves to its scope's held total unfloored and a host-sized close answered with that total is its own quantity, at the match and at the current execution alike | any host, by the OCA-Reduce groups and the quantity grid it declares (C: a scope fraction); the Pine adapter does not reach it: it emits no `ScopeFraction`, and it answers a close of its scope's whole total with `ExecutionGridPolicy::ExplicitUnits`, whose grid check never asks whether the request settles in one fill | **one definition of settling in one fill** (the stable group-recipient ordering, the absorbed-deduction rule's finding 2). Rule 2 (a), mechanism: the representable-quantity refusal change's grid rule admits the book's own quantity for a request that settles it in one fill, and the absorbed-deduction rule's absorption makes a sub-ulp outstanding total take nothing, for a host of any venue; the two now agree. Rule 2 (b), knob: none. What moved: a run in which such a request closes its scope's total now closes it whole -- a whole-scope fraction was floored onto the grid and closed short, leaving a dust lot (before the absorbed-deduction rule such a run stopped wherever the floored units absorbed the total too, code 6, discriminator 7), and a host-sized close answered with its scope's total was refused `InvalidTerms` and left the lot open, before the absorbed-deduction rule as after: the `grid-absorbed-*` rows of `tests/test_native_group_keep_handle.cpp`, whose fraction closed 1.1000000000000001 of a 1.1000000000000227 lot on 2a03c658. The representable-quantity refusal change's own battery answers every scenario's hash as before, the absorbed-deduction rule's absorption and C-host batteries are unchanged (no grid), the grid-fraction group-deduction scenario of `tests/test_native_unrepresentable_refusal.cpp` (an outstanding total that takes 0.3) is still floored, and no pinned hash moved. Pinned by `tests/test_native_group_keep_handle.cpp` (kernel-only). |
| the margin model's check points on an intrabar path -- `NativeMarginCheckKind::IntrabarSample` (`include/pineforge/native_host.hpp`; C `PF_NATIVE_MARGIN_CHECK_INTRABAR_SAMPLE`), offered at every delivered sample after the script bar's first of a `lower_tf` path matched as `ContinuousSegments`, at that sample's price, immediately before it is matched (`NativeExecutionConsumer::deliver_intrabar_script`, `src/native_execution_consumer.cpp`) | Every host with a margin model and such a path, through `margin_check_allowed`. The former `intrabar_sample_checked` selector is gone. The order link no longer rejects margin calls based on `piece_count`. It walks each piece in `OrderLink::bar` (`src/source/order_link.cpp:438-475`). | **a check point of the kernel's own** (the margin-schedule correction, item 3; the kernel/adapter differential study's acid finding A). Rule 2 (a), mechanism: a run with no whole-bar waypoint model measures its maintenance requirement where its path is -- at each delivered sample -- the rule the docs and `native_run_spec.hpp` stated and the kernel had not kept (it checked the first sample and after fills only); nothing in it knows a venue, and a host that checks somewhere else suppresses the points it does not share, as for every other kind. Rule 2 (b), knob: none -- the path is the run's own declaration, and a one-price distribution path (`synthesized`, `DistributionSamples`) is not offered the point, since a request armed at a discrete point is matched only at a later one. What moved: a margin run on a continuous intrabar path whose book crosses its line inside a bar now books that call at the crossing sample (the kernel/adapter differential study's intrabar probe: 55 points offered, a slice at 105 where none was booked). TradingView's magnified broker does the same at its own intrabars (a private fixture set: the first call at the first lower-timeframe low that crosses; a model of the check at TradingView's intrabars books every row of those tapes, the intrabar margin correction). No pinned value moved. Pinned by `tests/test_native_margin_intrabar_samples.cpp` (kernel-only) and the "intrabar margin on tapes" section of the private test `test_adapter_margin_schedule_differential`. |
| the path a post-fill margin check measures -- `NativeExecutionConsumer::margin_segment_origin` (`src/native_execution_consumer.cpp`), the phase the `AfterApplied` re-arm hands `margin_sizing_price`: the waypoint the segment into the fill's driver point starts from, with the fill price as the point's own mark | every host with a margin model on a path walked by its modeled waypoints (no intrabar path), through the `AfterApplied` point `margin_check_allowed` admits | **a mechanism correction** (the intrabar margin correction). Rule 2 (a), mechanism: a request matched at a driver point was reached on the segment into it, so the book its fill leaves still faces that point's waypoint -- a limit filled on its way down to the bar's low faces the low, a short filled on its way up faces the high -- and the scan that started strictly after the point's phase measured a path the book had not finished; the waypoints the path already passed stay out. The roll check instead starts at the chart open and measures the signed price of each look. Nothing in it knows a venue. Rule 2 (b), knob: none. What moved: a post-fill point after a fill matched on a segment now measures that segment's destination waypoint -- on a high-first bar O100 H101 L80 C81 a buy limit at 95 measures 80 where it measured the close 81, and a low-first bar or a short filled on its way up is called where nothing was (`tests/test_native_margin_post_fill_path.cpp`, kernel-only); a fill at a waypoint's own price, the open's included, measures what it did. The engine books that call on the fill's bar, as `ab9714be`'s entry-bar suffix did; the differential's M7-B pin moved to that answer, 10 @80. One v19 witness value moved with it: `tests/test_publication_witness.cpp` Config03, a short filled on its way up a bar, now called at that bar's high (461a919ebdcd41e9 -> 4593ef08ab33e045); the corpus is 312/312, moved 0. |
| the samples of a retained lower bar -- `NativeExecutionConsumer::deliver_intrabar_script` (`src/native_execution_consumer.cpp`): a bar the direct four-sample walk declines (a leg of zero length, an open at its own low) is walked through its own four turning points, the repeated one included, where the general `ENDPOINTS` sampler filled the missing point uniformly; a bar that traded nothing at one price (volume 0, open = high = low = close) is one point, walked once, and has its four where the run asks for them (`walk_still_sub_bars`) | every host with a `lower_tf` path; the Pine adapter's magnified path (the TradingView intrabar import, `source::tradingview_magnifier_bars`, `src/source/magnifier_intrabars.cpp`) asks for them | **a mechanism correction** (the TradingView intrabar import). Rule 2 (a), mechanism: a retained bar supplies its own four ticks, and every sample is a check point of the margin model since the margin-schedule correction, so a sample between them measured -- and a request matched at -- a price the bar did not print at that point of its path; a bar that traded nothing at one price is one quote with no path. Nothing in it knows a venue: the rule reads the bar's own prices and volume. Rule 2 (b), knob: `walk_still_sub_bars`, which every host may set. TradingView's magnified broker walks an intrabar as its four ticks whatever their values (tape `pm2-i3-pooc-mag-0402-2000` of the private fixture set `intrabar_margin`: its first call is booked at an intrabar that opens at its low). What moved: an open-at-its-low bar's second mark is its low, 60, where the sampler put 77.5, and the call armed at that open is booked there; a zero-volume one-price bar gives one mark, as in version 1.16.0 (`tests/test_native_intrabar_turning_points.cpp`, kernel-only), and the sampler test's lower-path expectation moved with it (`tests/test_magnifier_ordered_sampler.cpp`: a sub-bar with a zero-length leg walks its corners). No witness value moved; the corpus runs no lower path (312/312, moved 0). |
| the presented bar -- `current_bar_`, `bar_index_`, `prev_bar_timestamp_` (`include/pineforge/engine.hpp`) | The kernel presents the callback point. The scheduler publishes the host's script bar in `play_chart_bar` (`pine_scheduler_native.cpp:767`), assigning `current_bar_ = working` (`pine_scheduler_native.cpp:911`) and `bar_index_` (`pine_scheduler_native.cpp:912`). The separate suppressed-tail publisher was removed. The scheduler scopes the input index with `InputBarIndexScope` (`pine_scheduler_native.cpp:512-517`) and advances `prev_bar_timestamp_` (`pine_scheduler_native.cpp:963`) after the bar. | **retained, the host's view; the fourth audit's E21 check e**. Execution reads its cursor, not this bar: `execute_current` converts at its cursor's rate and neither writes nor restores the host's clock (Section B's row). The broker-state hash folds none of the three, and `scripts/broker_state_hash_waivers.txt` waives `current_bar_` (a convenience copy) and `bar_index_` (a reconstructed cursor). While the Pine body runs, the host's bar is what these read: generated code's `time` and OHLC reads, the presented-clock readers `open_trade_profit` and `active_account_currency_fx`, and `strategy_stream_state_hash`, which folds `current_bar_` and `prev_bar_timestamp_` (`src/engine_stream.cpp`) |
| the run's words on the codegen-ABI class -- `input_tf_`, `script_tf_`, `script_tf_seconds_`, `last_bar_index_`, `last_bar_time_`, `qty_step_` (`include/pineforge/engine.hpp`) | the Pine host alone. `scheduler_name_timeframes` sets the timeframe words from its scheduler's run spec (`script_tf_seconds_` `pine_strategy_host.cpp:2032`), and `scheduler_prepare_script_run` the feed's last bar. `apply_realtime_tail_horizon` narrows the last bar to a live probe's horizon, and `prepare_native_begin` copies the symbol's `qty_step` | **retained as the Pine host's run facts**. Generated code reads the timeframe words. The kernel reads them for the report (`src/engine_report.cpp`), the implicit chart feed and the chart-day partition (`src/engine_aux_security.cpp`), all of which a bare host reaches with them empty. A bare host's timeframes are its `NativeRunSpec`'s, which the consumer parses into its own. `last_bar_index_`, `last_bar_time_` and `qty_step_` sit in the hashed region and are waived as feed and symbol metadata; the timeframe words sit outside it. `script_tf_seconds_`'s comment used to place `script_tf_`'s writers in `engine_run.cpp`; it now names the one writer (the documentation consistency checks) |
| the security-evaluator registry the Pine host fills -- `security_eval_states_`, `security_input_tf_`, `security_next_input_ms_` (`include/pineforge/engine.hpp`) | the Pine host. `declare_security_sites_to_kernel` clears the registry when the kernel takes the chart symbol's sites (`security_eval_states_` `pine_strategy_host.cpp:4088`). `scheduler_prepare_security_sequence` sets the input timeframe and resets the next-input cursor, and the auxiliary drive and the scheduler advance that cursor (`src/source/pine_aux_security.cpp`, `src/source/pine_scheduler.cpp`) | **retained by design §2.ii row m**: the kernel keeps the registry, the aggregator and one generic step, and the Pine semantics run in `src/source/pine_security_eval.cpp`. `security_next_input_ms_` is waived: the source scheduler's deferred-boundary state is hashed on the source side. `strategy_stream_state_hash` folds the registry |
| the auxiliary-feed seams -- `source_aux_security_feed_enabled`, `source_aux_security_input_view` (`include/pineforge/engine.hpp`, behind `PINEFORGE_HAS_AUX_SECURITY_FEED_V1`) -- and `last_error_` | the kernel declares both seams with an inert default (disabled, no bars: `src/engine_consumer.cpp`). It asks them once, in `prepare_native_security_feeds` (`src/engine_aux_security.cpp`), for the auxiliary slice it feeds the `request.security` evaluators. The Pine host overrides both from `strategy_set_aux_security_feed`'s bars (`src/source/pine_aux_security.cpp`). It writes `last_error_` when that setter refuses its input and when its run's preparation throws | **retained with the `auxiliary_feed` adapter-policy ruling above**. The Pine host drives its own auxiliary slice (the three measurements behind that ruling), and these seams are how that slice reaches the kernel's feed preparation. A bare host declares `NativeRunSpec::auxiliary_feed` and never meets them. `last_error_` is the handle's one error slot, which any layer that refuses a call writes |
| `last_run_status_` | The kernel records completion and failure. The stream cleanup callback installed by `PineScheduler::run_begin` records failure if `OrderLink::end` throws, even if the error text cannot be saved. | **retained, not hashed**: the handle's run status, outside the hashed region. The cleanup callback cannot throw, so it reports failure through the same status as the kernel. |
| `source_stream_entry_comment` (`include/pineforge/engine.hpp`) | nobody. The kernel's default (`src/engine_consumer.cpp`) and the Pine host's override (`src/source/pine_strategy_host.cpp`) both do nothing, so `stream_observe_entry` keeps the lot's own comment (`src/engine_stream.cpp`) | **dead, kept for the script ABI**. It is a virtual of `BacktestEngine`, which every generated strategy derives from, so deleting it moves every generated script's vtable: an `engine_script_run` epoch. It goes at the next one (`docs/native-refactor-progress.md`, "Scheduled for the next script-ABI epoch") |
| the magnifier report facts -- `bar_magnifier_enabled_`, `diag_magnifier_sub_bars_processed_`, `diag_magnifier_sample_ticks_processed_` (`include/pineforge/engine.hpp`) | the kernel, from the run spec's intrabar path and its driver statistics (`src/native_execution_consumer.cpp`). The Pine host writes them again at every bar callback, from its scheduler's magnifier switch and the context's driver statistics (`on_native_bar_open`, `on_native_bar`) | **retained, report-only**: the report's `bar_magnifier_enabled` and magnifier totals (`src/engine_report.cpp`), outside the hashed region. The kernel publishes them for a bare host itself (the C-surface row "kernel-owned report facts" above), so the Pine host's second write is an adapter-thinness question, not a boundary one |
| the timeframe report facts -- `diag_script_tf_ratio_`, `diag_needs_aggregation_` (`include/pineforge/engine.hpp`) | the Pine host alone. Its scheduler's run begin stores the ratio of the run spec's script and input timeframes and whether the run aggregates (`diag_script_tf_ratio_` `pine_scheduler_native.cpp:338`, in `PineScheduler::run_begin`), as the retired scheduler's run did before #254. A bare host's report reads 0 for both: the kernel does not write them | **retained, report-only** (the report aggregation correction): the report's `script_tf_ratio` and `needs_aggregation` (`src/engine_report.cpp`), outside the hashed region. Execution never reads them |
| `broker_fill_event_seq_` (`include/pineforge/engine.hpp`, in the hashed region) | the Pine host alone, one step per applied broker instruction (`broker_fill_event_seq_` `pine_strategy_host.cpp:1074`). The link calls `count_broker_fill` (`src/source/order_link_book.cpp:657`); the kernel only resets and folds it | **retained, hashed: the adapter's counter on the kernel's class**. Its placement facts (`signal_close_mc_fill_seq`) compare against it in fill-time gates that cross a bar; the execution authority is the kernel's own ordinal. It is folded into the broker-state hash (`src/engine_state_hash.cpp`), so moving it to the source layer's hash extension moves every run's hash: an epoch decision, not a docs change |
| `daily_stamp_calendar_` (`include/pineforge/engine.hpp`) | the Pine host alone, once per run before the first bar: it copies the installed symbol calendar (`daily_stamp_calendar_` `src/source/pine_strategy_host.cpp:3996`); the kernel only reads it (`daily_stamp_calendar_` `src/engine_aux_security.cpp:246`, `:446`) | **retained, not hashed**: a run input, constant for the run and empty without an installed calendar. It dates the trading day of a `D` feed's final stamp. It holds no order or fill state, so the broker-state hash does not fold it. A host that installs no calendar leaves it empty and every rule stays as before. |
| `broker_state_hashes_` (`include/pineforge/engine.hpp`) | the kernel under `KernelRecorded` (`src/native_execution_consumer.cpp`), and the Pine host at each script point it marks while recording is on (`scheduler_record_broker_hash` `pine_strategy_host.cpp:4827-4835`) | **retained, per driving mode** (design Q4): the report's per-bar hash series, waived as append-only report output that execution never consults |
| the position book's mirror -- `position_qty_`, `position_entry_price_`, `position_entry_count_`, `pyramid_entries_` (`include/pineforge/engine.hpp`, all hashed) | The order link stages the survivors of a close (`survivors` `src/source/order_link_book.cpp:588-597`) and books the stage with `commit_staged` (`src/source/order_link_book.cpp:620`). | **Settlement owns the mirror.** The old callback dust sweep and the separate source-slot overwrite were removed. Open-trade percentage readers still inspect `pyramid_entries_` (`engine.hpp:2238-2242`). |
| fields of the kernel's rows the Pine host amends -- `PyramidEntry::time`, `Trade::entry_time`, `Trade::exit_time`, `Trade::close_cause`, `Trade::exit_id`, `Trade::exit_comment`, `Trade::entry_incarnation`, `Trade::exit_from_bracket`, `Trade::qty`, `Trade::pnl`, `Trade::pnl_pct`, `Trade::entry_commission`, `Trade::exit_commission`, `Trade::commission` | The order link supplies the chart timestamp and index in `PhysicalExecutionContext`, and the exit labels with the settlement stage. `reported_cut` copies the units, both fees and the profit of each cut that the account has booked (`src/source/order_link_book.cpp:31-47`). | **Source labels, dates and the account's cuts.** Each cut is a row of its own. It carries its share of the opening fee and the fee of the fill that closed it. |
| `Trade::entry_bar_index` | The kernel copies the opening lot's `entry_bar_index` (`src/engine_orders.cpp:125`). `PineStrategyHost` subtracts the chart prefix on report copies in `prepare_sink_trade` (`src/source/pine_strategy_host.cpp:1433-1436`) and `presented_closed_trade` (`src/source/pine_strategy_host.cpp:1444-1450`). | **Chart-relative entry for display.** The broker hash omits the index (`fold_closed_row` `src/native_execution_consumer.cpp:14651-14667`). When the order/fill digest includes trade details, it reads the ledger's `entry_bar_index` (`src/native_execution_consumer.cpp:15214-15222`). |
| `Trade::exit_bar_index` | The kernel records the closing fill's `interval_index` (`src/engine_orders.cpp:126`). `PineStrategyHost` subtracts the chart prefix on report copies in `prepare_sink_trade` (`src/source/pine_strategy_host.cpp:1433-1437`) and `presented_closed_trade` (`src/source/pine_strategy_host.cpp:1444-1451`). | **Chart-relative exit for display.** The broker hash omits the index (`fold_closed_row` `src/native_execution_consumer.cpp:14651-14667`). When the order/fill digest includes trade details, it reads the ledger's `exit_bar_index` (`src/native_execution_consumer.cpp:15214-15223`). |
| `first_bar_open_` | The kernel records the first equity point's open in `record_equity_point` (`include/pineforge/engine.hpp:2191-2198`). `PineStrategyHost::scheduler_mark_report_point` clears it to NaN before the chart starts (`src/source/pine_strategy_host.cpp:4816-4819`); `scheduler_mark_curve_point` sets it to the open of chart bar zero (`src/source/pine_strategy_host.cpp:4822-4824`). | **Report only, not hashed.** `buy_and_hold` uses this open only when there is no first fill (`src/engine_metrics.cpp:819-822`). The broker hash waives `first_bar_open_` because matching and admission never read it (`scripts/broker_state_hash_waivers.txt:15`). |
| `Trade::entry_price` | `reported_cut` copies the account's entry price for each closed slice (`src/source/order_link_book.cpp:32-34`). The closed cut is the order machine's own event, only reported here: `reported_cut` copies it into a fresh row, with no branch, no list of kinds and no write to a kernel container. Settlement takes the staged row (`close_slices` `src/engine_execution.cpp:876-883`); without a slice the row takes the price the account has for the lot it closed (`row_terms` `src/engine_execution.cpp:76-83`). Only a preview, which comes before the account books, reads the price of the lot in the mirror. | **Settlement data, hashed.** `fold_closed_row` includes the entry price (`src/native_execution_consumer.cpp:14651-14657`) in the digest the broker hash reads (`closed_rows_digest` `src/engine_state_hash.cpp:174`). |
| open and closed extremes -- `PyramidEntry::max_runup`, `PyramidEntry::max_drawdown`, `Trade::max_runup`, `Trade::max_drawdown` | `OrderLink::Run::update_open_excursions` writes the open lots' extremes that have changed once the account has booked the round (`src/source/order_link.cpp:567-589`). `reported_cut` copies the run-up and the magnitude of the drawdown from each account slice (`src/source/order_link_book.cpp:31-47`); as for the entry price, it only reports the machine's own closed cut in a fresh row, with no branch, no list of kinds and no write to a kernel container. | **Source-owned excursions.** The account supplies each slice's extremes. |
| the carried extremes of the open lots at an account-factor change, and their never re-expressed copy -- `PyramidEntry::max_runup`, `PyramidEntry::max_drawdown`, `PyramidEntry::sampled_max_runup_pct`, `PyramidEntry::sampled_max_drawdown_pct` (`include/pineforge/engine.hpp`; the pair hashed, the copy hashed where it differs from the pair) | With variable FX the link retains price moves separately from money extrema (`sampled_max_runup_pct` `src/source/order_link.cpp:531-535`). Partial settlement scales retained extremes by the surviving share (`StagedLot::reduce` `src/engine_settlement_stage.hpp:119-124`). | **Separate price and money extrema.** The percentage readers use the sampled values when present (`sampled_max_drawdown_pct` `pine_strategy_host.cpp:1404-1406`). The old temporary restoration path has been removed. |
| the account-currency rate series -- `account_currency_fx_timestamps_`, `account_currency_fx_rates_` (`include/pineforge/engine.hpp`) | the kernel's setter, from the caller (`set_account_currency_fx_series`). Where the caller handed the account's rate in as a pair of currencies instead, the Pine host puts that pair's rates there as the run begins, and takes them out again at the next begin (`take_account_rates`). On a magnified run with a timestamped series, the Pine host swaps in a chart-bar copy of the caller's series as the run begins, in which every step that falls inside a chart bar moves to the next chart bar's open (`stage_chart_bar_fx_series`). It swaps the caller's series back at the next begin, unless the caller has set another one since (`restore_caller_fx_series`) | **retained, provider configuration for one run** (the chart-bar factor correction): each chart bar of a magnified run converts at the rate in force at its open, whichever intrabar point a fill or a margin check falls in. The kernel reads the staged series as it reads any series; the caller's series and the staged copy are kept in the host's own members, which are not kernel state |
| `Trade::entry_id`, `Trade::exit_price`, `Trade::is_long` (`include/pineforge/engine.hpp`) | `label_opening` reads the entry ID from the order that opened the lot (`src/source/order_link_book.cpp:415-420`). Settlement asks for it as it appends the row (`label_entry` `src/source/order_link_book.cpp:618`). | **Local copies.** `reported_cut` builds a row from the account's prices and side and the quantity of the cut (`src/source/order_link_book.cpp:31-36`). |
| the closed-row counters -- `win_trades_count_`, `loss_trades_count_`, `eventrades_count_`, `gross_profit_sum_`, `gross_loss_sum_` (`include/pineforge/engine.hpp`) | The kernel posts each close to the two sums as it appends the row. The three counts are worked out from the closed rows when somebody reads them, so nobody can set them. | **retained: the counts follow the report's rows**. Hashed (`src/engine_state_hash.cpp`). |
| the range-end report -- `range_end_trades_`, the extremes `max_equity_`, `min_equity_`, `max_drawdown_`, `max_runup_`, and `stream_warmup_mode_` (`include/pineforge/engine.hpp`) | the Pine host: `scheduler_record_range_end` produces report-only terminal rows and preserves ordinary stored marks in REALTIME; `PineStrategyHost::present_report` shapes only the caller-owned report copy through the engine's generic default-no-op presentation seam, before metrics are derived. Historical batch re-marks the tail. Both extremes stay with execution. Complete-prefix stream reports equal batch from the first realtime script bar; an open position at zero realtime bars retains the warmup mark, and mid-bar reads are host presentation, not a pinned batch boundary. Hypothetical terminal marks do not update execution extremes; restart/replay binds the exact library digest | **adapter-policy, the `report_open_position_at_end` row above** (design RP5 and §3.7 part 2): report shape, not a mark-to-market row, and the kernel's run-end producer is gated out of every Pine run. The extremes are hashed; the report rows are waived as report-only |
| `NativeHostCache` (`src/native_execution_consumer.hpp`) | the Pine adapter adopts its own subclass per run (`PineRunCache` in `src/source/pine_host_reads.hpp`, through `adopt_host_cache`). The consumer owns it, drops it at every run begin and never reads it | **retained as generic** (the host bookkeeping index cache): lookup state the host derives from its own bookkeeping. The host's private layout may change between releases: the strategy module compiles it with the headers that match its engine archive, and C callers pass an opaque handle. The live runner reads the engine base and its execution consumer directly only when the module declares the runner's `PF_STREAM_ENGINE_LAYOUT_VERSION` (`runner/main.cpp:758`). Use the same release for the module and runner on that path (see [ABI stability](../pages/abi-stability.md)). Nothing in the cache is hashed, recorded or read by the kernel, and the host verifies what it reads back. The header is not installed, so the in-tree source layer is its only user |

What N14 moved out of the archive, so the tables above are complete: the `barmerge` merge-flag rule
(→ `src/source/pine_security_eval.cpp`), the `PineMatrix` / `PineGenericMatrix` names (→
`NumericMatrix` / `GenericMatrix<T>` with deprecated aliases), the `pine_float_*` shim (→
`include/pineforge/source/`), the market-admission journal `pineforge::admission` (→ source layer,
gone since), TradingView's trail tick arithmetic (→ `compat/pine/`, gone since) and the live-tail /
probe-suppress overrides (→ `source::PineStrategyHost`, behind two kernel virtual seams the frozen C
setters call; on a bare host the seams keep the L1 ingress contract, accepted and inert). The Codex audit's remaining rows — the dead fill helpers `round_to_mintick_directional`
/ `apply_slippage` and the `observe_*` source-only observers — belong to separate work,
not residue of this table. What the second audit added: it found the N14 probe
structurally blind to the eighty-nine pending-row names whose spelling contains no `pine`
(`coof_*`, `pooc_*`, `market_admission_*`, `tv_carry_qty`) and to the one kernel global the adapter
sets; the families are ruled above by name, the global by mechanism, and
`scripts/check_kernel_residuals.py` holds the tables.

## Deprecated public spellings (rulings; removed for 1.0)

Two public surfaces spelled a TradingView name, and both were load-bearing: a public C ABI field a
compiled consumer reads by offset, and an enumerator of a shipped standalone C++ ABI. It was ruled
**alias and deprecate, never break**: the generic name became the primary spelling, the old name
stayed a value-identical alias (compiler-deprecated), and its removal was scheduled for
the next epoch of the ABI that carries it: the next `PF_ABI_VERSION`, and the namespace after
`lifecycle_v1`.

The four aliases are removed for 1.0.0, before the 1.0 compatibility promise begins, and
without those epochs: an alias shares its storage or its value with the primary spelling, so
removing it moves no offset, size, value, hash fold or mangled name, and neither epoch would have
anything to version. `PF_ABI_VERSION` was still 4 in 1.0.0 and `lifecycle_v1` stayed `lifecycle_v1`. <!-- verified HEAD -->
A consumer that still names an old spelling renames it and recompiles.
The generic names are rule 2's: the
fields are named for their resampling period, the domains for the fill-recalculation pass, and
neither for a Pine or TradingView setting.

This table is not one of the residual-vocabulary tables above. None of the four names is a symbol
or a string literal in `libpineforge_kernel.a`, and none is declared in the installed headers, which
the gate reads with comments stripped, so `scripts/check_kernel_residuals.py` has nothing of theirs
to rule: the row that pointed here from the residual section left with them.

| removed spelling | 1.0 spelling | ABI that carries it | what holds it |
|---|---|---|---|
| `pf_equity_stats_t::sharpe_tv` | `sharpe_monthly` | public C ABI (`include/pineforge/pineforge.h`, `PF_ABI_VERSION` 10) | Month-end-resampled equity simple returns (chart timezone, open-time bucketing), risk-free 2 %/yr, annualized ×√12, sample (N−1) stddev. A plain `double` again, at offset 48; `sizeof(pf_equity_stats_t)` 120 and `offsetof(pf_metrics_t, equity)` 648 are unmoved, pinned by `static_assert` in `src/c_abi.cpp` and checked from C by `tests/test_c_abi.c`. `test_removed_public_spellings` fails unless naming the old spelling fails to compile. <!-- expectation corrected: 9 -> 10, because the order machine, native margin notice and pending order mirror require a rebuild. --> |
| `pf_equity_stats_t::sortino_tv` | `sortino_monthly` | public C ABI (as above) | Same resampling, population downside deviation vs the monthly risk-free; offset 56. Held on the same terms. |
| `exit_legs::Domain::Coof` | `FillRecalc` | standalone C++ ABI `pineforge::exit_legs::lifecycle_v1` | The fill-recalculation re-entry pass: the host re-ran its script after a fill and observed the rest of the same bar (`coof` abbreviated `calc_on_order_fills`, the Pine adapter's name for it). The class and its header have been removed since, so neither spelling is left to hold. |
| `exit_legs::Domain::MagnifierCoof` | `MagnifierFillRecalc` | standalone C++ ABI `lifecycle_v1` (as above) | The same pass on a magnified sub-bar. Removed since with the class. |

**The serialized report keys do not change.** `sharpe_tv` and `sortino_tv` remain the JSON keys of
the report's `metrics.equity` dictionary, built by `docker/run_json.py`. They are ruled
**report-schema names**: a schema key is a wire format, not an identifier, and renaming it would
break every consumer of the report for no mechanical gain. The ctypes mirrors in
`scripts/run_strategy.py`, `docker/run_json.py`, `tutorial/run.py`,
`benchmarks/throughput/grid_search_repro.py` and `docs/pages/ffi-python.md` name the C fields, and
`_stats_dict` in `docker/run_json.py` writes these two under their report keys
(`EQUITY_REPORT_KEYS`). `scripts/test_report_schema_keys.py`, a `ci_preflight` stage, pins the whole
`metrics.equity` key list in its pre-1.0 order and the value behind each of the two keys.

**Portability.** The anonymous union behind the C alias was the one C11 construct in the public C
headers; strict C99 was made to accept it by spelling it `PF_ANONYMOUS_UNION` (`__extension__
union` on GCC and Clang). The union, `PF_ANONYMOUS_UNION` and the `PF_DEPRECATED` macro that marked
the two old fields left `pineforge.h` with them, and `test_native_c_api_c99` still compiles both
public C headers at `-std=c99 -pedantic-errors` with extensions off.

## Kernel capabilities the Pine adapter does not declare (the rulings the feature gate holds)

Rule 3 below makes every bare-host capability opt-in, so that adapter runs stay byte-identical by
construction. Its cost is a standing question, which the second R5 audit asked of the L8 price grid
and the L9 risk limits: is a run-spec feature the adapter never sets a *boundary decision*, or *dead
weight*? This section answers it for every such field, not only those two, and
`scripts/check_native_feature_rulings.py` (CTest rows `test_native_feature_rulings` and
`test_native_feature_rulings_mutations`) holds the answer. It reads `struct NativeRunSpec`, reads
what `PineExecutionAdapter::project()` assigns — the source layer's one spec construction site — and
fails when a field is neither declared by the adapter nor ruled in the table below, when a ruling
names no executed native consumer that spells the field, or when a ruling outlives an adapter that
has started declaring the field.

A kernel capability has two legitimate consumers: the adapter, when TradingView's outcome can be
reproduced through it byte for byte, and a native host (C++ or C), which is whom the kernel is for.
"The adapter does not use it" is therefore not a defect by itself; it is one when nobody decided it.
Three kinds of decision:

- **native-only** — the capability is generic and complete for native hosts. Reproducing TradingView
  through it was *attempted and measured*; what is left diverges in kind, and closing it would spell
  TradingView's rule into the kernel (rule 2). The adapter will not declare it, and that is not a gap.
  A native-only ruling must name a native example that exercises the capability and a test that pins it.
- **adapter-policy** — the kernel's default is what the adapter needs, and TradingView's own rule runs
  in the adapter on top of it.
- **adapter-hook** — the adapter does consume the capability, through a begin-time hook instead of the
  spec field.

Every line number in this section names its symbol on this tree, which
`scripts/check_doc_anchors.py` re-verifies on every preflight.

<!-- native-feature-rulings:begin -->
| `NativeRunSpec` field | ruling | what the adapter runs instead | measurement and ruling of record | executed native consumers |
|---|---|---|---|---|
| `price_grid`, `grid_rounding` | **native-only** | The old `source_trigger_threshold` override was removed. The machine computes limit reach in `trigger` (`src/order_machine.cpp:1001-1010`). The adapter uses `nearest_tick` (`pine_adapter.cpp:180-181`), `bar_fill_price` (`pine_strategy_host.hpp:888`) and `PriceGrid::directional` (`price_grid.hpp:68`). | R5-3 and design risk E7 ruled `None` for the adapter before the work began; the alternative was measured anyway (raw levels submitted, `QuantizeFillsAndTriggers` with `HalfUp` declared). L8b closed the first blocker (no run aborts). The second has no remedy on either side: TradingView quantizes per order kind (stop and limit legs and a trail's activation on the quantized bar; the trail stop, the running best, stop-limit entries and the `calc_on_order_fills` cursors raw), the grid is one rule for the run, and the old N13 trial moved 30 pinned checks in 4 units; this is historical evidence, not a current-head result; a per-kind mask would spell that inconsistency into the kernel. The corpus cannot arbitrate (every probe runs a 0.01 tick on an on-grid feed; 5 of 312 differ in an engine-only column). Permanent witness: `tests/test_adapter_grid_relower.cpp`, whose section 5 pins the trail stop the grid fires a bar early. Design row PG and §3.6 | `examples/native/native_price_grid_strategy.cpp`, `examples/native/native_price_grid_c.c`, the private test `test_native_price_grid` |
| `risk` | **native-only** | The old adapter risk update and intraday close helpers were removed. The link supplies limits (`most_loss_per_day` `src/source/order_link_calls.cpp:418-438`), changes days at `start` (`src/source/order_link.cpp:320-332`) and evaluates `risk.passed` (`src/source/order_link.cpp:630`). | Pine's risk calls are per-bar statements, so a limit reaches the adapter on script bar 0, after `project()` (`pine_strategy_host.cpp:581`) and the kernel's `configure` (`pine_strategy_host.cpp:603`) have fixed and digested the spec. In the risk-lowering comparison (`tests/test_adapter_risk_relower.cpp`), the drawdown latch sampled at the close only and still admitted a reversal. The loss-day streak settles the day's net realized result; the intraday loss closes at the path's adverse extreme, refuses every placement and withdraws the book; the fill cap charges slots, transfers quota and closes at the bar's better extreme. Both loss limits and the fill cap start a risk day at the first window and after each comma in `session`; `U` continues the same day. Continuous or unset sessions roll at midnight in the exchange time zone. With the kernel seeded on the corpus, 3 of 4 cap probes diverge (3840 of 3916, 312 of 604, 2370 of 2384 rows; re-derived by `scripts/check_seeded_risk_experiment.sh` since the kernel/adapter differential study). `strategy.risk.allow_entry_in` counts only at an entry's call, while `allowed_open_directions` is checked at every fill; the adapter leaves that limit at `Both`. Design §3.6 | `examples/native/native_risk_limits_strategy.cpp`, `examples/native/native_trail_risk_strategy.cpp`, `tests/test_native_risk_limits.cpp`, `tests/test_native_c_api.c` |
| `max_abs_units` | **adapter-policy** | The order link sets the entry limit in `most_units` (`src/source/order_link_calls.cpp:414-416`). The former adapter fill-time gate has been removed. | design row MG2 (R5-1): the resulting-book cap is the generic one. Measured by N12's scenario `PS` in `tests/test_adapter_risk_relower.cpp`: two-unit entries against a limit of 3 leave the adapter at 4 and the kernel cap at 2 | `tests/test_native_resting_matching_contract.cpp`, `tests/test_native_run_spec.cpp` |
| `max_open_lots` | **adapter-policy** | The link sets `entries` from `pyramiding` (`src/source/order_link.cpp:42`). The machine checks `cap` (`src/order_machine.cpp:1794-1797`) against the projected book. The native setting spelling remains `max_open_lots` (`pine_adapter.cpp:716`). | design row MG3 (R5-1). The entry limit applies once, at the first eligible point, to the trades then open. A resting entry is not checked again at its fill. The earlier adapter's per-cycle count kept a slot after a close or another entry's exit freed it (`test_pyramiding_count_differential`). Since the resting-entry signal-state correction a resting LIMIT entry no longer counts, and one the count admitted fills over the cap. Since the residual-margin correction's SB the later market entries of a flat bar are refused at the fill once the book holds the cap. A recorded divergence: the retention stands until a re-lowering decision. The adapter state consolidation tried the lowering and kept the count: on the kernel's cap four corpus probes moved away from TradingView, for want of the first-eligible-point rule (the kernel/adapter differential study's P4b); it fixed the reservation divergence measured beside it (P10), so a default `strategy.exit(from_entry)` under FIFO now reserves its entry's own quantity, the oldest lots first, as TradingView does | `tests/test_native_resting_matching_contract.cpp`, `tests/test_native_margin_model.cpp` |
| `initial_margin_fraction` | **adapter-policy** | The Pine precommit override and projected maintenance model were removed. The link supplies the percentages in the account terms (`margin_long` `src/source/order_link.cpp:250-254`); `Account::asked` (`src/order_money.cpp:272-314`) checks the order against funds. | design row MG4 and the former projection's wave-4 ruling: a positive initial requirement would refuse some openings the adapter admits. Measured both ways by the kernel/adapter differential study (the private test `test_adapter_margin_schedule_differential`, M11): the kernel's gate declines a 1x long whose entry fee the adapter admits (`InitialMargin`), and admits a gap-up add the adapter refuses against its signal-time equity; `ab9714be` books the adapter's answer both times | `tests/test_native_precommit_view.cpp`, `tests/test_native_margin_model.cpp` |
| `report_open_position_at_end` | **adapter-policy** | The host owns the range-end shape: `scheduler_record_range_end` (`pine_strategy_host.cpp:4319-4334`) marks open lots at the final close and updates the stored equity point outside realtime. For a live or ended stream, `PineStrategyHost::present_report` (`pine_strategy_host.cpp:4253-4275`) updates the report copy. | design row RP5; the kernel reads the field under `KernelRecorded` only, which `scripts/check_adapter_spec_shadowing.py` gates | `examples/native/native_sized_report_strategy.cpp`, `tests/test_native_report_truth.cpp` |
| `calculate_unfinished_period` | **adapter-hook** | The host calls `include_batch_script_tail` (`src/source/pine_scheduler_native.cpp:343`) when it starts a run whose last chart bar is over although its usual hours go on behind the last input. | A script calculates a chart bar when it is over, the last one too, on every timeframe, and never an unfinished one. The field asks for exactly that one. One word for the run cannot say when a bar is over all the same: a later row was handed in, or the chart's own bar or a later one, or the market's listed days end it there. A stream and the live runner keep the bar open. A program that sets the field gets the unfinished period calculated on every timeframe, also within the day. | `tests/test_selected_window_native_counts.cpp`, `tests/test_native_calc_timing.cpp` |
| `open_bar_view` | **adapter-policy** | `Complete`: TradingView's bar-open scheduling and its `calc_on_order_fills` callback read the whole script bar (`NativeOpenBarView::Complete` at `native_run_spec.hpp:112`); the adapter keeps the default `NativeRunSpec::open_bar_view` (`native_run_spec.hpp:616`) | design rows CT4 and E5: the open-only view is opt-in because the adapter needs the full bar | `examples/native/native_calc_on_fills_strategy.cpp`, `tests/test_native_calc_timing.cpp` |
| `subscriptions` | **adapter-hook** | For eligible requests on the chart symbol, the host calls `declare_timeframe_subscriptions` (`pine_strategy_host.cpp:4055`) when it starts the run. | `same_symbol_sites_routable` (`pine_strategy_host.cpp:4092-4165`) checks the run and each site. The chart symbol's sites stay together: a dated schedule, a chart day partition, a magnified or aggregated chart, or a site that needs source delivery keeps them on the host. `declare_security_sites_to_kernel` (`pine_strategy_host.cpp:4046-4089`) declares no series for a site of another symbol: `merge_foreign_security_sites` merges its rows per chart bar. | `examples/native/native_htf_strategy.cpp`, `tests/test_native_htf_subscriptions.cpp` |
| `auxiliary_feed` | **adapter-policy** | the adapter's own auxiliary drive: the chart-slice mapping and the deferred first bucket (`src/source/pine_aux_security.cpp`) | retained on three measurements: 0 of 312 corpus probes install an auxiliary feed; the reference platform's chart slice leaves pre-range coverage inert where the kernel folds it by time, and evaluates after the bar's matching pass where the kernel delivers before it (`tests/test_native_auxiliary_feed_twin.cpp`, rows B and C). Design §2.iv | `tests/test_native_auxiliary_feed.cpp`, `tests/test_native_auxiliary_feed_stream.cpp` |
| `quantity_tolerance` | **adapter-policy** | The adapter's old `1e-10` rules for quantities and its sweep of small lots were removed. A script's book counts whole steps of its symbol (`cut`, `src/order_machine.cpp`), or units of `0.00000001`, larger ones for very large sizes, where the symbol declares none, so a close leaves no smaller rest. | the representable-quantity refusal change (the maintainer ruling of audit X1, part b): opt-in and absent by default, and no script declares it. It is for a program whose own sizes can end a little short of a lot. The removed rules had been measured one by one (design §3.9b). `test_pine_dust_sweep_paired` holds both books to a recording of decimal quantities: a sale of 0.3 closes lots of 0.1 and 0.2 whole and leaves no rest | `tests/test_native_quantity_tolerance.cpp` |
<!-- native-feature-rulings:end -->

What the table does not cover, on purpose: request kinds and host members the adapter never emits or
calls (`Sized`, `ScopeFraction`, `native_open_lots()`, …). Their rulings live beside the feature
(design §4.1 E3 for `Sized`; the C header's COVERAGE block for the host surface), and the audit scoped
this section to what a run *declares*.

## The C surface: routes and rulings (the C policy-hook integration)

A C host drives the same kernel a C++ host does, so every generic capability a C++ host reaches owes a
C host either a route or a ruling that says why not — and "no size-prefixed POD yet" is a to-do, not a
ruling. In 1.0 each such to-do is a row of the 1.0 C boundary table (`docs/pages/native-engine.md`)
that names its scheduled lane, or says it has none: C-SURFACE-2 (1.1.0) takes the execution preview,
the applied event's origin and label, a closed row's entry comment and the replace options. The census of `NativeStrategyHost` is the COVERAGE block of `include/pineforge/native_c_api.h`,
held by `scripts/check_native_c_api_surface.py`, which since this lane also classifies every C
enumeration against its kernel twin value by value. This section records the lane's decisions on the
surfaces the third audit named (the third review §3.1 "What breaks G1" 4, findings E12 f7 and E13 f4). Every line
number names its symbol on this tree.

**C routes for the Pine adapter's native operations.**

| C++ hook | C route | witness in `tests/test_native_c_api.c` |
|---|---|---|
| `WaitForApplied::first_match` / `WaitForApplied::scope` | `arm_first_match` and `arm_scope` on the request | the arm-relation scenario |
| `native_sized_units` | `strategy_native_sized_units_v1` (`native_c_api.h:3029`), reading a SIZED request's own sizing block | the sizing-query scenario |
| `resolve_execution_terms`, price half | `on_execution_terms`: price, opening shape and grid policy | the terms-hook scenario |
| Opening admission | The kernel applies the margin check for C hosts. | the initial-margin scenario |
| `resolve_anchored_level` | `on_anchored_level` (`native_c_api.h:2466`) | the anchored-level scenario |
| `hash_host_extension` | `on_hash_extension` (`native_c_api.h:2477`): a 64-bit digest folded after the kernel's own bytes | the hash-extension scenario |

**What stays as it is, and why.**

| surface | ruling | reason |
|---|---|---|
| `cancel_all` (`native_host.hpp:1197`) / `cancel_where` answer a count, not a `CancelResult` per request (E12 f7) | **retained** | A bulk cancel is many commands in one call, and each withdrawn request records its own `CancelledEvent` with its own `CancelReason` — dependants of a cancelled parent included — in the history a host already polls (`strategy_native_events_v1`). That is the per-request answer; the count is the call's summary. A result vector would restate the history in a second, allocating shape that C could not take without a caller-sized array. The C spellings answer the same count (`strategy_native_cancel_all_v1` `native_c_api.h:2702`). |
| `cohort_add` (`native_host.hpp:1216`) / `cohort_remove` answer `void` (E12 f7) | **retained; the typed receipt is a named follow-up** | The kernel judges every enrolment into a `CohortReceipt` (Applied, InvalidHandle, UnknownOrigin, TerminalOrigin) and folds it into the continuation (`hash_cohort_receipt` `native_execution_consumer.cpp:14771-14779`, since v19 once, at the enrolment, into the running digest the continuation carries), so a replay that diverges there diverges in the hash. Nothing that matches or settles reads it: a roster is a relation the close reads at its match, and a refused enrolment is a member the close does not take. A host that needs the receipt AT the call needs `NativeStrategyHost::cohort_add_result` first, a kernel-header change outside this decision; its C spelling would then be an `_ext_v1` with a receipt word. Until then `strategy_native_cohort_add_v1`'s `PF_NATIVE_OK` means the enrolment was issued. |
| `native_sized_units` (`native_host.hpp:1245`) / `native_liquidation_price` answer `std::optional<double>` (E12 f7) | **retained** | Observation queries, not commands: each empty is documented cause by cause in its own comment (unconfigured, non-positive money or denominator, a below-one-step quotient; no margin model, no maintenance fraction for the side, a flat book, no finite solution), and every cause is a fact the host can read itself. A typed reason would name what the caller already knows. C answers `PF_NATIVE_ABSENT` and NaN (`strategy_native_liquidation_price_v1` `native_c_api.h:3001`). |
| `pf_native_working_v1` without the leg's anchor or its parent, opening or cohort relation (E13 f4) | **carried** | The C++ host reads them off `NativeWorkingRequest::definition`, so the C readout's relation tail carries them: `anchor` (`native_c_api.h:1672-1683`) through `arm_scope`, the request as the kernel holds it now (an armed leg reads ABSOLUTE with its installed level). |
| `hash_source_extension` (`engine.hpp:1086`) | **C++-only** | The deprecated spelling of `hash_host_extension`, kept so an existing C++ subclass compiles and folds unchanged. A C host has only ever had the current spelling, `on_hash_extension`. |
| `NativeReportPolicy::KernelRecordedAtHostMarks` (`native_run_spec.hpp:72`) | **carried** | Under it the host names each report point from inside its own callbacks. A C++ host marks through `NativeStrategyHost::mark_native_report_point`, a C host, whose policy is `PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS` (`native_c_api.h:673`), through `strategy_native_mark_report_point_v1` (`native_c_api.h:2881`); both reach the same kernel producer. A mark outside a running HostMarks run returns false, in C `PF_NATIVE_E_STATE`. |
| `strategy_set_path_order` (`pineforge.h:1260`) refuses an out-of-range mode | **retained** | The `void` ABI v4 signature stays unchanged; a refusal records `setting_rejected`, readable through `strategy_get_last_error`, `strategy_get_last_error_code` and `strategy_last_run_status`. Its accepted values are `pf_native_path_order_e`'s (`native_c_api.h:879`); declaring `path_order` in `pf_native_run_spec_ext_v1` also refuses an unknown word with `PF_NATIVE_E_TAG`. |
| the enumerated `int32` fields of `pf_pending_order_v1_t` (`strategy_pending_order_get` `pineforge.h:1424`) | **no C names in the header; generator-owned** | The mirror is generated from the Pine source host's resting-order record by `scripts/gen_pending_order_mirror.py` (held by its `--check` source guard) and self-described at run time by `strategy_pending_order_layout`. Its enumerated fields are the source layer's order vocabulary, not a kernel enumeration. A C name for them belongs in that generator, which owns the struct, so that it cannot drift from the mirror — never hand-written beside it. |
| `strategy_configure_native_v1` (`c_abi.cpp:1266`) versus `strategy_configure_native_ext_result_v1` (`native_c_host.cpp:4242`) | **retained legacy base plus typed additive route** | A base specification the kernel rejects still returns `-1` and latches `Failed`, preserving its frozen caller contract; a Ready misuse retains that Contract latch. The C boundary refuses arguments, a Running phase and a Completed hash hook without entering kernel configure, so a read cannot reconfigure its host. The extended result call validates before its first configure, writes `pf_native_spec_error_t` / `pf_native_spec_field_t`, and names reused-host session-key and run-number refusals; no old signature or layout moved. |
| `strategy_configure_native_fx_curve_v1` (`pineforge.h:564`) | **typed additive route** | `strategy_configure_native_fx_curve_ext_v1` writes the C twin of `NativeFxCurveValidation` and its offending index. The old `-1` route remains unchanged, while a C caller can now distinguish a decreasing timestamp, non-positive rate, allocation failure or wrong phase. |
| `on_native_timeframe_bar` (`native_host.hpp:837`) and `NativeTimeframeBarContext::interval` (`native_host.hpp:761`) | **query routed** | The callback signature stays frozen. `strategy_native_timeframe_bar_interval_v1` is valid only during that callback and copies the kernel calendar interval without deriving it from the delivered bar or delivery timestamp. |
| `magnifier_sub_bars_total` / `magnifier_sample_ticks_total` (`engine_report.cpp:603-604`) | **kernel-owned report facts** | The generic intrabar driver already increments `sub_bars_processed` (`native_execution_consumer.cpp:10798-10800`) and `sample_ticks_processed` (`native_execution_consumer.cpp:10828-10829`) for each retained path; the kernel now publishes those same counters for bare hosts. They are report fields, not new durable state: the existing `native_continuation_hash` fold of `NativeDriverStatistics` (`native_execution_consumer.cpp:1828-1833`) sees the same values, so no hash contract moves. |
| `pf_native_lot_excursion_v1` (`native_c_api.h:1811`) | **additive fee tail** | `entry_commission` carries the C++ `ClosedLotExcursionFacts::entry_commission` in account currency. The callback table publishes a trailing layout marker so F4 callers still receive the base facts length; current callers receive the fee tail without changing `PF_NATIVE_API_VERSION`. |
| `strategy_outputs_set_enabled` and the eight `strategy_outputs_*` readers (`pineforge.h`, group `pf_outputs`) | **additive runtime exports** | Output collection is off by default, and nothing a run computes reads the record. The event copy is size-prefixed like `strategy_pending_order_get`, and the current `PF_ABI_VERSION` is 10. The writers are C++ only in this version (the BASE-CLASS SEAMS rows of `native_c_api.h`): a C host declares no outputs, so its handle answers every reader as empty. <!-- expectation corrected: 9 -> 10, because the order machine, native margin notice and pending order mirror require a rebuild. --> |

## TradingView-calibrated kernel mechanisms (rule 2's own account)

Rule 2's amended test asks two things of a kernel site whose comment names TradingView:
is the *mechanism* generic, and would the alternative be hash-visible surface for a choice the
run has already made? This section answers both for **every** such site, so that the rule as
written is one this tree passes.

**How the population was taken.** Over the kernel's own compile closure — the thirty-five
translation units of `PINEFORGE_KERNEL_SOURCES` plus the headers directly under
`include/pineforge/` and `src/*.hpp` — a case-insensitive search of *comment* lines for
`TradingView`, a `TV` word, `Pine` or `barmerge` found **433** lines when this section was
written. Section A's residue was then deleted, and on a later tree the same search
finds **378**: `engine.hpp` 56, `timeframe.cpp` 43, `pineforge.h` 34, `timeframe.hpp` 27,
the five `ta_*.cpp` 71, `session_time.cpp` 15 and `session_time.hpp` 12,
`engine_aux_security.cpp` 14, `engine_orders.cpp` 13, `ta.hpp` 13, `map.hpp` 11,
`drawing.hpp` 10, `native_execution_consumer.cpp` 7, and single digits in twenty-six further
files. The first question to ask of each is not what it says but whether it documents **live
code**: for every hit, the next non-comment, non-blank line was read. That split the population
in two, and the split was the finding.

### A. Detached comment residue — deleted by the detached-comment and mask cleanup (rule 5, not rule 2)

Four of the audit's named "compiled kernel sites" documented functions the R5 lowerings had
deleted: the comment had survived the code. They were never rule-2 questions; they were rule 5's
"legacy to be extracted over time", and what was left to extract was the *text*. The detached-comment and mask cleanup
extracted it — 312 comment lines, each span replaced by one sentence naming the live generic
mechanism, comment-only and object-identical — so no block below exists in the tree any more.
The table records, at the tree the doc wave read, what each block described and what replaced it.

| the deleted block (lines at the doc wave's tree) | what it documented | the live generic mechanism |
|---|---|---|
| `src/engine_orders.cpp`, lines 203-210 | `strategy.oca.reduce`: a filled sibling reduces every other sibling's remaining quantity | `native_order`'s `GroupEffect` (`GroupEffect` `native_order.hpp:522`) with `ReservationReducedEvent`, resolved in `src/native_order.cpp`: a group member's effect on its siblings is cancel-or-reduce, named by the request |
| `src/engine_orders.cpp`, line 350 | TradingView's deferred-flip growth rule (`tv_carry_qty`) | none in the kernel: the carry survives only as a frozen POD field name, ruled in the residual table |
| `src/engine_orders.cpp`, line 350 | the opening margin guard `required_margin = qty * fill_price * margin_pct / 100` | `NativeMarginModel::initial_long` / `initial_short` and `initial_margin_fraction`, with `AdmitWithHostMargin` for a host that owns the check |
| `src/engine_orders.cpp`, lines 350-355 | TradingView same-tick multi-entry sequential-fill semantics | the consumer's same-point fill order, by acceptance and incarnation ordinal |
| `src/engine_run.cpp`, lines 162-186 | `process_orders_on_close` semantics | the spec field `NativeCloseExecution::AfterCalculation` (`NativeCloseExecution::AfterCalculation` `native_run_spec.hpp:42`) |
| `include/pineforge/engine.hpp`, lines 1262-1330 | TradingView freezes default market-order sizing at the signal bar | `native_order::SizePrice` (`Signal`, `SignalOnTick`) with `SizeTime::AtAcceptance` — a request value that names no platform |
| `include/pineforge/engine.hpp`, lines 1352-1381 | TradingView liquidates intrabar, before the bar-close script body | `NativeMarginModel` (`native_run_spec.hpp:158-164`) sets each side's maintenance fraction and the shortfall multiple. The account of a program looks at every waypoint before the calculation there, and a call trades at that look's price (`look_at_point` `src/native_execution_consumer.cpp:5483-5494`). |
| `include/pineforge/engine.hpp`, lines 918-952 (the row first named lines 73-180, which were and are live code: `ClosedLotExcursionFacts`, `PyramidEntry`, `Trade`) | the ten-significant-digit money rule | the shared `money_round` `order_action.hpp:524` |

### B. Live kernel mechanisms with a calibrated number — each passes the amended rule 2

| kernel site | the mechanism | (a) generic because | (b) a knob would be | pinned by |
|---|---|---|---|---|
| `session_wall_minute_ms` `src/timeframe.cpp:226-244` (the `TradingView` comment `sha256:22dd8b53bc8a0f011e4054c89193e5214da5925f78b4c693c4253eaecc344da2` :204-207) | `session_day_stamp_real_ms` `src/timeframe.cpp:678-681` uses local midnight without a schedule and the session's stamp otherwise | the run supplies the timezone and session | a separate origin would repeat the schedule | `tests/test_native_calendar.cpp`, `tests/test_session_day_anchors.cpp` |
| `session_period_last_traded_close_ms` `src/timeframe.cpp:1299-1317` and `last_traded_close_before` `src/timeframe.cpp:1236-1254` | the calendar supplies the last traded close of a day, week or month. When the schedule declares trading days, the weekly and monthly fallback uses that mask. | the run supplies the session and timezone | a separate completion rule would repeat the calendar | `tests/test_calendar_aggregation_wm.cpp`, `tests/test_session_calendar_extra.cpp` |
| the session-day split `crosses_boundary` `src/timeframe.cpp:1366-1374` | calendar periods split on the session-day clock, not the civil one | continuous-session instruments need a session-day clock whatever platform asks; the class comes from `spec.type` | hash-visible surface for what `spec.type` decides | `tests/test_session_day_anchors.cpp` |
| the aggregated bar's label `bar_label_ms` `src/timeframe.cpp:2693-2720` | an intraday bar uses its grid open. A daily bar uses its bucket open. Weekly and monthly bars open with their first trading session where the run lists days off or special hours, and use the first traded day's stamp elsewhere. | the calendar and feed determine the stamp | a second label rule for the same bucket | `tests/test_calendar_aggregation_wm.cpp`, `tests/test_calendar_wm_open_utc_fastpath.cpp` |
| intraday completion by `reaches_close` `src/timeframe.cpp:1816-1819` or `closed_by_caller` `src/timeframe.cpp:1752-1755` | the input reaches the bucket end, or the caller's close reaches it and the next input leaves the bucket | both tests use the times of the supplied bars | a separate rule for a boundary the calendar already defines | `tests/test_calendar_aggregation_wm.cpp`, `tests/test_native_htf_subscriptions.cpp` |
| `set_native_periods` `src/timeframe.cpp:2500-2545` installs the feed's stamps. With a known successor, `period_changes` `src/timeframe.cpp:2044` tests the boundary. | a pause and reopening within one daily feed period do not split the day | the feed dates the session | a holiday table in the kernel | `tests/test_calendar_aggregation_wm.cpp` |
| the recorded fixed grids, `intraday_bucket` `src/timeframe.cpp:381` and `fixed_day_core` `src/native_calendar.cpp:1212` | on `0930-1200A0900U1300-1600` the grid starts at 09:00 and the first bar is clipped to the 09:30 stamp, while a comma starts a new grid at its window's open; on `1700-1700` the grid and stamp both start at 17:00, also where nothing trades before 18:00, and on `1800-1700` both start at 18:00. The bar's cell and the host's eligible trading span are distinct | the declared session and timezone determine the grid. The same recorded choices drive the symbol timeframe clock and the two native fixed writers. An explicit session argument has its own grid; calendar periods and trading-day eligibility keep their existing rules | a grid field would restate a choice the declared windows already make. Calibration: the 60- and 240-minute charts of one recorded instrument and the 45- and 240-minute chart opens of another in #985 | `tests/test_split_session_htf_buckets.cpp`, `tests/test_oanda_day_stamp_grid.cpp` and `tests/native_chart_grid_e2e.py` |
| `bar_path_uses_high_first` `src/engine_path_resolve.cpp:23-27`, `compute_ohlc_path_legs` `src/magnifier.cpp:96` | with only OHLC the intrabar walk order is unknowable, so the open-proximity heuristic picks the first leg | **and the knob exists**: `NativeRunSpec::path_order` (`NativePathOrder` `native_run_spec.hpp:250-254`) states `HighFirst` / `LowFirst` explicitly | already spelled, and `Auto` is the default that moves no identity | `tests/test_native_run_spec.cpp`, the private test `test_native_price_grid` |
| `round_to_mintick` `include/pineforge/engine.hpp:1517-1519` calls `nearest_tick` `include/pineforge/order_action.hpp:524-527`, which uses `tick_index` `include/pineforge/order_action.hpp:508-511` | nearest-tick rounding by floor(price / tick + 0.5), without an epsilon | a tick ladder is the instrument's, declared as `price_tick`; the generic surface over it is `NativePriceGrid` + `NativeGridRounding` | TradingView's **per-order-kind** quantization is exactly the knob that would not be generic — it is the measured content of the `price_grid` native-only ruling above | the private test `test_native_price_grid` |
| `ta::ATR` `include/pineforge/ta.hpp:562-563` and the overloads taking `prev_chart_close` `include/pineforge/ta.hpp:582-583` | average true range over Wilder's `RMA` | a caller that skips bars supplies the preceding chart close for the true range | a second averaging rule would define a different indicator | `tests/test_ta_rma_warmup.cpp`, `tests/test_recompute.cpp` |
| `ta::StdDev` `include/pineforge/ta.hpp:749` (the historical `TradingView` comment `sha256:7010eddcf393d7255ac8dc4bf922e251a32ad4009f365f5f97dd509b947d9e09` :735-747) | population standard deviation by default | population and sample deviation are standard alternatives | the constructor already accepts `biased` `include/pineforge/ta.hpp:763` | `tests/test_ta_indicators_extras.cpp` |
| `float_band_eq` `include/pineforge/ta_compare_band.hpp:38` | an absolute 1e-10 float comparison for indicator equality | an epsilon band is needed by any float comparison; the width is the calibration | a band-width field on a comparison the indicators share | `tests/test_dmi_parity.cpp`, `tests/test_ta_osc_edge.cpp` |
| the two delivery rules, `bucket.first_index` `src/native_execution_consumer.cpp:12151-12164` (lookahead) and `clear_if_gapped` `:12135-12138` (gaps) | on historical input, deliver a completed bucket at its **first** contributing bar (lookahead), and **clear** the series on a bar it publishes nothing on (gaps) | both are delivery rules over a bucket the aggregator already closed; neither reads a platform. They are spec fields: `NativeTimeframeSubscription::lookahead` / `::gaps` | already spelled, and both default to the rule that moves no identity | `tests/test_native_htf_subscriptions.cpp` |
| `pf_native_subscription_v1::lookahead` `include/pineforge/native_c_api.h:2149`, `::gaps` `include/pineforge/native_c_api.h:2153` | the C spelling of those two rules | since the typed delivery enums both words are typed and named after the kernel's own delivery rules (`pf_native_lookahead_e` `include/pineforge/native_c_api.h:797`, `pf_native_gaps_e` `:808`); the C header no longer names `barmerge` at all, and the migration page maps Pine's words onto them — a *pointer to the reader's vocabulary*, not a justification | — | `tests/test_native_c_api.c` |
| the authoritative-feed partition `src/engine_aux_security.cpp` | a feed is the venue's own bars of one timeframe; its stamps are the period partition | already ruled: design §2.ii row s, and the residual table's own row | the policy knob is installing the feed or not | `tests/test_native_htf_subscriptions.cpp`, `tests/test_native_security_feed_l4d.cpp` |
| `session_template_knows_early_close` `src/engine_security.cpp` | the instrument-class classification: how a period of a series ends on a day that ends early | the accessor is removed with its last caller; the class is the instrument's own fact, declared in the spec | `NativeRunSpec::series_on_chart_grid`: a run's series go by the class; with it a day, week or month with bars of its own waits round the clock for every class | `tests/test_native_htf_subscriptions.cpp` |
| `skip_entry_bar_high` / `skip_entry_bar_low` `include/pineforge/engine.hpp:266-267` | the intrabar-fill excursion mask: the part of a bar traversed before a priced entry filled is not that trade's excursion | the mask is generic — an excursion is measured from the fill — and since the detached-comment and mask cleanup no host raises the flags: the excursion provider declares where its fill sat and the kernel derives the pair from the bar's path (`declare_opened_lot_entry_bar_mask` `src/engine_path_resolve.cpp:90`); with no declaration the kernel samples the whole bar | already spelled the generic way: `owns_lot_excursions()` + `closed_lot_excursion` hand the whole measurement to a host | `tests/test_l11a_host_excursion.cpp` |
| the frozen `pf_pending_order_v1_t` field names | the reflection table of an append-only C ABI POD | already ruled: the residual tables above, held by `scripts/check_kernel_residuals.py` | renaming is an ABI break | `scripts/test_check_kernel_residuals.py` (the gate's own suite, CTest row `test_kernel_residuals`) |
| the C ABI's documented vocabulary — `src/c_abi.cpp`, `include/pineforge/pineforge.h`, `src/engine_metrics.cpp`, `src/engine_report.cpp`, `src/engine_trade_accessors.cpp` | the exports are the contract; the comments say what a Pine consumer called the same number | already ruled: the `inputs_` / `get_input_*` / `syminfo_metadata_` row above. No kernel decision reads a Pine name | the export names are frozen | `scripts/check_c_abi_runtime.py`, `tests/test_native_c_api.c` |
| the generated-code runtime's spellings — `session_time.hpp`, `str_utils.hpp`, `matrix.hpp`, `generic_matrix.hpp`; `map.hpp`, `color.hpp`, `drawing.hpp`, `log.hpp` | two cases. The first four headers have neutral primaries with exact deprecated `pine_*` forwards or aliases for generated code. The last four keep Pine-named primaries with no neutral alias (`PineMap`, `pine_color`, `pine_drawing_error`, `pine_log_*`) | already ruled, name by name, by the residual table's two rows above: the `pine_time` row (deprecated spellings) and the `PineMap` row (primaries, whose neutral spelling is an open codegen decision, the third review GAP-15) | dropping an alias or renaming a primary is a codegen change | the ruled-name gate |
| `native_matching::ladder_trail_stop` `src/native_matching.hpp`, reaching the core as `native_order::ActivationGrid::ladder_tick` | a trailing stop that stands a whole number of price ticks from a running best that is itself a ladder point IS the ladder point that many ticks away, spelled so no binary64 ULP hides it from the side it is reached from; everything off the ladder keeps `best -/+ offset` raw | a stop `ticks` ticks behind a best is a ladder distance at every venue with a tick ladder, and the rule reads the run's own declared `price_tick` — data, never a platform. It is a defect of arithmetic, not a policy: `11.44 - 5 * 0.01` is `11.389999999999998792` against the ladder point `11.390000000000000568`, so a print that IS 11.39 missed a stop the run had put five ticks under 11.44. Both ends are decimal numbers measured on the host's ladder and only the ladder index is exact between them | nothing, because the run had already decided it — it declared the ladder (`NativeRunSpec::price_tick`) and the host spelled the distance on that ladder (`TrailTicks`, or an equal price distance), so a "raw subtraction or ladder point" switch would put a hash-visible choice on the public surface for an answer already given. Nor is this the per-order-kind quantization the `price_grid` row rejects: nothing is rounded ONTO the ladder, and a sub-tick best, a fractional-tick offset or a run with no declared tick keep the raw level bit for bit | `tests/test_native_trail_stop_ladder.cpp` (kernel-only, batch and stream: the explicit trailing best seed's own 11.44 / 5-tick case against a low of exactly 11.39, its buy mirror, and the three off-ladder shapes pinned bit for bit), with the tape row in the private test `test_trail_activation_tick_reach` (`e14-us_eq_b-long-shallow-next` 7/7) and the two paths agreeing in `tests/test_adapter_grid_relower.cpp` section 5. Measured by TradingView's tape (the explicit trailing best seed) and by the price-grid trial from the other side (the price-grid comparison: one ULP off on ~14% of (best, offset) pairs), closed by the integer-tick trailing stop; design `native-feature-parity.md` §3.6.2 |
| `native_order::Trail::best_seed` `include/pineforge/native_order.hpp` | where a trail's running best STARTS: absent, the arm's own print; present, a floor on it — the favourable one of the seed and that print | the level is a number the host hands over exactly as it hands over an `arm_price`: the kernel neither derives it nor knows what named it, and a second venue drives it by passing a different number. A trailing stop that rides from its activation rather than from the next print is an ordinary broker shape | nothing, because the old start was not a choice the run had made another way — it was wherever the arm happened to land (the arm threshold on a crossing, the first live print when the request was born already armed), so there is no second spelling to defer to and nothing for a hook to answer; a request field is admissible, opt-in and hashed only when present | `tests/test_native_trail_best_seed.cpp` (kernel-only, batch and stream, the absent-seed controls pinned as same-host properties of the continuation digest rather than as its pre-field values, because that digest folded the host's own zoneinfo root when the change landed — the timezone-content identity change made it portable across hosts, but it still moves with the installed tzdata release, so the properties stay); the C tail by `check_trail_best_seed_tail` in `tests/test_native_c_api.c`. The need was measured by the trailing activation measurement and the tick-threshold fill measurement — TradingView's `lab tv` tapes book every trail exit at activation ∓ the offset, never at the kernel's own start — and closed by the explicit trailing best seed; design `native-feature-parity.md` §3.6.2 |
| `build_close_numbers` and `record_close_trade` `src/engine_orders.cpp` | a closing row's percent P&L is its NET P&L (both commissions deducted) over its entry cost at the same account-currency rate; the excursions the kernel samples itself include the exit fill and sit on the net open-profit basis (the entry commission deducted, the favorable magnitude floored at 0); a row whose P&L is exactly zero counts as even | accounting definitions over the row's own booked numbers -- entry cost, commissions, fill price -- so another venue is driven by its own fees and fills; nothing branches on a platform | a gross/net or tolerance switch over report arithmetic the run's fee terms already decide. The question this row used to leave open was whether the net basis also applied to a host-owned excursion's magnitudes (RULING A48's hook). The host excursion and bracket-cause integration closed it (`684800bf`): a provider's two magnitudes are recorded as it answered them, and the net basis applies only to the magnitudes the kernel samples | the corpus parity gate (`scripts/check_corpus_parity.sh`: 312 recorded trade lists carrying the percent P&L and both excursion columns, byte-pinned to the baseline; the excursion columns are read against TradingView's exports as report-only deltas, not graded, `scripts/verify_corpus.py`) and `tests/test_max_contracts_held.cpp` (a zero-P&L row counted even); the calibration records are the comments at the site (the kernel vocabulary cleanup reworded them to the mechanism) |
| the indicator library -- `include/pineforge/ta.hpp`, `src/ta_moving_averages.cpp`, `src/ta_oscillators.cpp`, `src/ta_extremes_volume.cpp`, `src/ta_volatility_trend.cpp`, `src/ta_misc.cpp`, `include/pineforge/window_sum.hpp`, `include/pineforge/math.hpp` | each indicator implements its Pine `ta.*` / `math.*` definition -- warm-up and na rules, the window call-site ring, the compensated window sum, tie and epsilon rules -- and its comments record the TradingView tape or export that calibrated each number (the `ta::ATR` and standard-deviation rows above are two of them) | an indicator is a function of its inputs, the same for every venue; generated strategies call exactly these classes, and where two textbook conventions genuinely compete the choice is a per-instance option (`ta::EmaSeeding`), never a branch on the platform | a convention switch on every indicator, for a choice the script already made by calling that Pine function | the kernel-only TA suites `tests/test_ta_*.cpp` and the corpus parity gate |
| the formatting library -- `include/pineforge/str_utils.hpp`, `src/str_utils.cpp` (`str_tostring`, `str_format_values`, `str_format`) | the number text of Pine's `str.tostring` / `str.format` built-ins: a number's shortest round-trip decimal spelling, scaled and rounded half-up on its digits, or by the exact value (the default, a pattern with a `%` and `str.format`), the `percent`, `volume` (K / M / B / T) and pattern modes (a pattern as Java's `DecimalFormat` reads it), MessageFormat placeholders and quoting, `NaN` and `Infinity` -- the published rendering TradingView's exported tapes pin (the number-format measurement), ported from the codegen formatter (the formatter edge comparison) by the source arithmetic correction; the `mintick` mode, which generated code delegates to it, writes the price in whole ticks with the same digits | a formatting library is a function of its inputs, the same for every venue, as the indicator library is: it spells a number the way the source language's own `str.*` library defines, and no kernel order, fill, settlement, margin or hash code calls it -- among the kernel translation units only `src/str_utils.cpp` names these functions | a rendering switch on functions whose definition the calling script chose by calling them | `tests/test_str_number_format.cpp` (the formatter edge comparison's 42-case edge battery, every numeric string of the number-format measurement's TradingView exports, byte-identical output on macOS arm64 and Linux x86-64) and `tests/test_str_utils.cpp` |
| the language calendar functions -- `include/pineforge/session_time.hpp`, `src/session_time.cpp` (`timeframe_time`, `local_hour` and its siblings, `session_in_market`, `session_trading_day_open_ms`, ...) | the definitions of Pine's `time()` / `time_close()` / bare-time / `session.is*` built-ins for generated code: session and timezone parsing, the invalid- and 24-hour-session spellings, `time("60")` day keying, `session.is*` on daily charts, each comment naming the tape that pinned it | the inputs are data -- a session string, a timezone, a timeframe -- so another venue is driven by its own session template; nothing branches on a platform, and a native host's calendar is the separate generic `native_calendar` | a rules switch on functions whose definition the generated script chose by calling them | `tests/test_session_time.cpp`, `tests/test_pine_time_day_stamp_grid.cpp` and the corpus parity gate |
| `present_session_day` `src/native_execution_consumer.cpp:10233`, presenting `NativeDecisionContext::in_session` `include/pineforge/market_driver.hpp:200` and the three facts after it | a script bar reads membership at its label or its first eligible instant, whichever is later. A neighbour outside the session or on another session day marks the corresponding day edge. The run uses held neighbours first, otherwise the calendar's eligible slots across breaks. When the opening fixed cell is clipped at the day's stamp, the next eligible grid open inside its nominal width also opens the day. If that cell reaches the day's close, the opening bar also closes the day. The run's first bar opens its day, a batch's final bar closes it, and a D/W/M bar holds whole days | the session, timezone, chart width and neighbours belong to the run. The grid supplies its own clipped opens | a switch would restate the run's calendar and input. A live probe recomputing a still-forming final bar reads `closes_session_day_open_ended`; all four facts are presentation and fold into no digest | the C scenario in `tests/test_native_c_api.c`, `tests/test_native_session_day_utc.cpp` and `tests/test_native_session_day_zoned.cpp` cover the callback and calendar paths |
| `NativeExecutionConsumer::script_bucket_completions` `src/native_execution_consumer.hpp:869` | before a run, how an input span aggregates into script bars: which input bars complete one, and which complete one on a period boundary, under the run's own timeframes, zone and session (the execution-rate and clock correction, item 4) | any host that aggregates a finer feed asks it before its first input; the answer is the run's own `TimeframeAggregator` over the span and spec fields -- the real-end / chart-close completion and the session-day split this table already rules generic -- and nothing branches on a platform | none: a const query with no spec field, nothing hashed and no state moved; the host decides what the answer means for it (the Pine scheduler reads it instead of running its own preview aggregator) | `tests/test_native_script_bucket_completions.cpp` (kernel-only: the Pine scheduler's preview on the K1 zones, across DST, windowed sessions and 1D/1W/1M) |
| `PhysicalExecutionContext::account_fx` `include/pineforge/execution.hpp:92`, read by `build_close_numbers` `src/engine_orders.cpp:91-102` and handed by `append_open_position_report_rows` `src/native_execution_consumer.cpp:11075-11087` | a closing or mark-to-market row converts at the account-currency rate its execution names -- a mark at a report point's instant, a fill at its own cursor -- and at the presented clock's rate when it names none, as before (the execution-rate and clock correction, item 3) | the rate is data a host of any venue supplies with the row it asks for; nothing branches on a platform, and the row's currency is the basis its provider's magnitudes are recorded in | none: no spec field; a caller names the rate per call, and a call naming none converts exactly as before | `tests/test_adapter_range_end_fx.cpp` (a stepped FX curve in eight cases around the range end, plain and aggregated charts) |
| `NativeExecutionConsumer::execute_current` `src/native_execution_consumer.hpp:513` | a current execution converts at its cursor's rate, threaded through its terms facts, inspection, preview and settlement contexts, and neither writes nor restores the host's presented clock, so its own hooks and the host after it see the frame's clock; its preview `inspect_current_execution` converts at the rate the execution would take (the execution-rate and clock correction, item 5) | an execution converting at its own instant's rate is the same for every host and venue, and the host's presented clock stays its own | none: the rate is the one the run already chose (the cursor's instant), carried as data | `tests/test_native_current_execution_rate.cpp` (kernel-only) |
| `NativeExecutionConsumer::validate_current_execution` `src/native_execution_consumer.hpp:1118` | a current execution refuses a request bound to a host roster (`BindCohort`) as `UnsupportedRequest`, before its point is taken and whatever the roster holds: it admits the owners a current execution serves (`Independent`, `BindOpening`, `BindOpenings`), and the journal does not ask again. Since R4 slice C it had admitted `BindCohort` as well, which the evaluation then left unevaluated, so a roster holding a live lot failed the run with "native current evaluated allowance mismatch" and an empty one answered `UnreadyOwner`; its read-only preview (`inspect_current_execution`) settled what the execution could not (the recalculation fill-order correction) | one legality rule decides a command before any point is taken, the same for every host and for the C surface (`strategy_native_execute_current_v1` answers through this validation); a roster read at the match is not a membership fixed at the command, which is what the documented contract names (`docs/pages/native-engine.md` "Selected exposure and current execution") | none: no spec field or hook. A refused request stays queued and fills at the next match like any market close; a host that wants a cohort's lots closed at once fixes its roster first (`BindOpenings`), as the Pine adapter's immediate closes do | `tests/test_native_current_cohort_refusal.cpp` (kernel-only: a live and an empty roster refused, then filled as queued closes; a fixed roster executing at once) , `tests/test_native_cohort_sliced_close.cpp` (its preview rows: the roster close's preview is refused, the same selection's settles) and `tests/test_adapter_live_state_equivalence.cpp` (reversals seed 3246599, which the failure used to end) |
| the chart's daily partition, `chart_day_partition_` `include/pineforge/engine.hpp:1949`, made available through `RuntimeAmbient::day_partition` `src/runtime_ambient.hpp:39` | On intraday input, `prepare_chart_day_partition` `src/engine_aux_security.cpp:568-593` uses the daily feed's stamps. Without that feed, a session with a night leg first can use the installed calendar or the chart's own bars. | the feed, schedule and bars supply the dates | the host uses `build_calendar_day_partition` `pine_strategy_host.cpp:3997-4004` for the dated case and otherwise calls `prepare_chart_day_partition` `pine_strategy_host.cpp:4006-4007`. The scheduler presents the result in `AmbientDayPartitionScope` `pine_scheduler_native.cpp:676-677`. | the private test `test_o_close_pct_day_anchor` and `tests/test_chart_day_memo.cpp` |
| the bar-time accessors -- `_decompose_bar_time` `include/pineforge/engine.hpp:1789-1798` and `_bar_hour` through `_bar_weekofyear` `include/pineforge/engine.hpp:1801-1808` | the presented bar's stamp broken into calendar fields in UTC, memoized per stamp | a function of the stamp alone, and UTC is the engine's storage timezone | none: they read no spec field and fold into no digest. They are protected `BacktestEngine` members, part of the codegen contract. Their comment claimed that generated code reads them for Pine's bare `hour` / `minute` / `dayofweek`. It does not: the codegen transpiler emits `pine_hour(current_bar_.timestamp, syminfo_.timezone)` and its siblings on the exchange timezone (`pineforge_codegen/codegen/tables.py` at the corpus's pinned commit `f3285d79`), which are the language calendar functions above. No generated strategy in `corpus/` names a `_bar_*` accessor. The comment now says so | `tests/test_chart_timezone.cpp` (`_bar_hour()` is the UTC hour) and `tests/test_intraday_rollover_chart_tz_l4a.cpp` |
| the conventional offset spellings of `timezone_accepted` `include/pineforge/native_calendar.hpp:224` (its comment's "TV sign" line) | `UTC+05:30` and `GMT-4` mean what they say: five and a half hours ahead of UTC, four behind (ISO 8601's sign), where a POSIX `TZ` string of the same shape means the opposite; a POSIX rule string keeps POSIX's own sign | a zone spelling is data, and the sign is the one a venue printing `UTC+8` means; nothing branches on a platform | a sign-convention switch over a spelling whose meaning is fixed | `tests/test_native_calendar.cpp` (`resolve_civil("UTC+05:30", …)` and `resolve_civil("GMT-4", …)` against their fixed instants) |
| the grid and lot helpers -- `tick_grid_price` `include/pineforge/engine.hpp:1559`, `price_grid_decimals` `include/pineforge/engine.hpp:1563`, `level_on_price_grid` `include/pineforge/engine.hpp:1568-1573`, `apply_qty_step` `include/pineforge/engine.hpp:1625-1629`, `apply_exit_qty_step` `include/pineforge/engine.hpp:1645-1649` (their calibration comments sit above each) | nearest-tick and price-grid quantization and the lot-increment floors | **not a kernel mechanism**: no kernel or source-layer code calls any of them (`tests/test_f6_dead_kernel_members.cpp`, witness 2). The adapter runs its own copies of the per-order-kind tick rounding (ruled native-only in the `price_grid` row above) and sizes its own lots; a native host declares a price grid and a quantity grid in its run spec | nothing to spell. They are kept only for the checks of the suites that reach them, and they leave with those checks | `tests/test_stop_tick_rounding_l4d.cpp`, `tests/test_level_grid_snap_l4d.cpp`, `tests/test_qty_step_epsilon_floor_l4b.cpp` |

The rows above account for the whole population. The documentation consistency checks re-took it on its own tree
with the search this section describes: **369** comment lines in 44 of the 92 files of the
kernel's compile closure. Each line is one of four kinds: a row of this table (the site's own row
or a category row: the indicator, formatting and calendar libraries, the C ABI vocabulary, the
authoritative-feed store), a residual-table ruling, or descriptive. A descriptive line names the
adapter's own copy, contrasts a Pine identifier, points a reader at Pine's vocabulary, or records
history. No line justifies a live kernel convention by TradingView without a row. The fourth
audit's closure grep had found eighteen that did. They are the last four rows: the chart-day
partition, the bar-time accessors, the offset sign and the grid and lot helpers no production code
calls. No gate holds the classification: the vocabulary gate reads names, not comments, so a new
comment is held by review against rule 2. Two entries were recorded here as open questions rather
than as violations; the R5 follow-up wave closed both:

- **The C delivery words are untyped. CLOSED by the typed delivery enums.**
  `pf_native_subscription_v1::lookahead` and `::gaps` were `uint32_t` 0/1 words where every
  other enum-valued C field is translated by an exhaustive switch onto a `pf_native_*_e`. They
  now have their own typed spellings — `pf_native_lookahead_e` and `pf_native_gaps_e`, named
  after the kernel's own delivery rules rather than after `barmerge` — read through an
  exhaustive switch whose `default` is `PF_NATIVE_E_TAG`. The fields stay `uint32_t` and the
  row's layout did not move, so no epoch question arose.
- **The excursion mask's flags are kernel state only the adapter sets. CLOSED by the detached-comment and mask cleanup.**
  The generic answer already existed beside them (`owns_lot_excursions`); now no host writes
  the pair at all. The excursion owner declares where its opening fill sat
  (`declare_opened_lot_entry_bar_mask`, C: `strategy_native_declare_opened_lot_entry_bar_mask_v1`)
  and the kernel derives both flags from the bar's own path, walked in the leg
  order the run declared. The two booleans remain durable, hashed lot state, so
  removing them is still an epoch decision — recorded in their own row above.

Two session-flag questions the session-day rule left open were decided by the kernel session-day integration:

- **Session-day facts at a bar with nothing held after it. RULED retained (E26-6).** A stream's
  bars, the stream warmup's last bar and a live probe's forming bar have no bar held after
  them, so `closes_session_day` (and a live probe's open-ended reading) steps the calendar one
  eligible input slot on. An early close the session string does not declare is invisible there:
  streamed, the last bar before such a close does not close its day, while a batch of the same bars
  closes it (the bar held after it is the next session day's) and TradingView's tape flags it
  (`test_stream_cannot_see_an_undeclared_early_close` in
  the private test `test_native_session_day_facts`). The kernel does not guess a close the input and
  the calendar do not show: `NativeRunSpec` carries no early-close or holiday calendar, and the
  remedy is that calendar, a spec extension of its own, not a rule here. Historical bars are
  immune, because the next bar held is the next session day's.
- **The Pine session flags are kernel storage. RESOLVED by moving them (E26-7).**
  `prev_in_session_` and the three flags were `BacktestEngine` members only the adapter wrote
  and only generated code read, and `chart_bar_ismarket` a kernel member only the adapter
  called. The kernel computes the facts now, the flags are `PineStrategyHost`'s (generated code
  reaches them unqualified through that base, as before), and `prev_in_session_` and
  `chart_bar_ismarket` are gone: no Pine session state is left on the kernel class. The move is
  a layout change inside the unshipped `engine_script_run_v18`, as R5 N14's move of the <!-- verified HEAD -->
  live-tail flags was, and moves no hash (none of them was folded).

### Wave G KERNEL-EDGE: rule 2 rulings

| Kernel capability | Generic mechanism | Why no platform knob is added | Executed witness |
|---|---|---|---|
| FX roll predecessor | A curve step is measured between successive **walked** driver points. A synchronous `execute_current` fill keeps its own execution cursor and readback, but cannot replace the path predecessor, whose time may be earlier than the fill's decision floor. | The immutable FX curve and the path coordinates already determine each rate change for every host. A switch would only permit duplicate or missed checks. | `tests/test_native_kernel_edge.cpp` N1; audit F6a (an unpublished probe) |
| Session-day neighbours | Batch uses its held input neighbours. A stream or open-ended edge uses the calendar's previous or next eligible input slot, which skips a declared closed window without rolling the session day. | Session and timezone are run data. Neither a venue name nor an adapter callback chooses the neighbour. | `tests/test_native_kernel_edge.cpp` N2; the private test `test_native_session_day_facts` tapes; audit F10a/S7/F10c |
| Final script bucket | Batch end and `stream_end(true)` calculate a pending bucket if its final contributing input reached the calendar's last-traded close. `stream_end(false)` and a feed stopped inside its session leave it pending. | Completion follows the declared session and input intervals, not a source-language end-of-history flag. There is no completion policy field. | `tests/test_native_kernel_edge.cpp` B1; two unpublished audit probes |
| Host report mark | `NativeStrategyHost::mark_native_report_point` exposes the existing kernel report producer to a C++ host that chose `KernelRecordedAtHostMarks`, and answers whether a mark was accepted. A C host marks with `strategy_native_mark_report_point_v1`. | A host supplies only the timestamp and cadence; the kernel defines the equity point for every venue. The existing report policy is the choice, so no new knob is needed. | `tests/test_native_kernel_edge.cpp` G1; an unpublished audit probe |

The final-script-bucket row describes the default native-host lifecycle.
A historical Pine run also calculates its last bar when the bar itself or a
later one was handed in, or when the market's own days end it at the last input,
as specified in
[Strategy lifecycle](@ref lifecycle_historical_calendar_tail). That chart
calculation creates no input bar and does not complete a pending requested
series. Continuing streams keep their normal completion rules.

`FeedTolerant` warmup may omit in-session slots while realtime confirmed-bar
pushes still refuse an in-session gap under either slot-label policy. This is a
feed admission asymmetry, documented with the stream contract; it introduces
no new kernel policy.

### Wave H H-THIN: rule 2 rulings

| Kernel capability | Generic mechanism | Why no platform knob is added | Executed witness |
|---|---|---|---|
| One civil-date helper: `native_calendar::native_civil_date` and `native_civil_days` (`include/pineforge/native_calendar.hpp`) | Proleptic-Gregorian day arithmetic (Hinnant's `civil_from_days` / `days_from_civil`) in integers. The calendar, the time-of-day fields, the timeframe helpers and the report's month keys read it, where each kept its own copy. The report's UTC month key covers every `int64_t` millisecond timestamp and is carried as `int64_t` through the report folds; its memo caches only seconds strictly inside +/-2^40. | A pure function of its arguments: a calendar has no venue variant and nothing to choose. | `tests/test_utc_month_key_arithmetic.cpp` against `gmtime_r` in range and against independent Gregorian cycles at timestamp extremes; `tests/test_native_calendar_hash_witness.cpp` unmoved |
| The aggregation predicate: `native_calendar::pairing_aggregates` and `NativeStrategyHost::native_aggregates_input_bars()` (`include/pineforge/native_host.hpp`) | Whether the pairing the kernel resolved for a run's input and script timeframes makes its script bars buckets gathered from the input (a same-unit or fixed multiple, a fixed or calendar input under a calendar script bar) rather than the input bars themselves. | A query of the pairing the run already resolved: it reads the spec and decides nothing. The Pine adapter's copy read the two literals and parted from the kernel on one-bucket and monthly pairings. | `tests/test_aggregates_input_bars_literals.cpp` |

### Wave XSYM-D: rule 2 ruling

| Kernel capability | Generic mechanism | Why no platform knob is added | Executed witness |
|---|---|---|---|
| Instrument feeds: `NativeInstrumentFeed` in `NativeRunSpec::instrument_feeds`, read by a `NativeSeriesSource::InstrumentFeed` series keyed by (instrument, timeframe) | (a) Another instrument's own bars are data: each carries its own open and close (`close_ms`), and on each accepted input the series is handed, in feed order, every bar not yet handed over that has closed by the input's `NativeInterval::last_traded_close_ms` (lookahead off) or opened by its `open_ms` (lookahead on); `gaps` is the subscription contract's. A second venue or platform is driven by changing the feed's data alone -- its bars and their closes -- and the kernel guesses no calendar for the instrument (the chart side reads the run's own calendar interval of the input, which a raw-label host's zero-length partition does not carry, so it is resolved from the label) | (b) None: `lookahead` and `gaps` are already the subscription's delivery rules, and the merge reads only the bars' own intervals against the input's, so any "which merge" switch would restate what the installed data already decides. Opt-in (rule 3): with no feed installed the spec digest, every delivery and every run are what they were. What stays out of the kernel is the reference platform's: the barmerge mapping, the context starting at the range start (the installed feed's own first bar), symbol canonicalization, `syminfo.*` in the requested context, `ignore_invalid_symbol` and the caller-supplied reference series -- the adapter's, codegen's or the requests manifest's. Calibration: XSYM-DESIGN (report section 3.3) predicted all 203 witness bars from the reference outputs alone with exactly this rule (chart timeframe <- feed timeframe: 15 <- 15, 130/130; 1D <- 1D, 31/31; 1D <- 1D, one day late, 21/21; 1D <- 240 with lookahead on and `[1]`, 21/21), and the first and last of those witnesses were reproduced bar for bar through the adapter (130/130, 21/21; synthetic reference outputs, cited by slug, never in the repository) | `tests/test_native_instrument_feed.cpp` (kernel-only, synthetic bars: a foreign session, a foreign daily close after the chart's, the weekend under both `gaps`, a finer feed under a daily chart with lookahead and `[1]`, history before the first input, the context start, the raw-label partition, every refusal, the stream refusal, digests and continuation), `tests/test_native_instrument_feed_twin.cpp` (the same cases through the Pine adapter, field for field) |

### Wave W15 KERNEL-CAL: rule 2 rulings

Owner-approved generic calendar corrections (2026-09-29). Each row answers the rule's two
questions: the mechanism, why it is generic, and why no knob is needed.

| Kernel capability | Generic mechanism | Why no platform knob is added | Executed witness |
|---|---|---|---|
| A calendar bucket closes once, on its period's actual last input bar: the close-once guard (`current_emitted_complete` `src/timeframe.cpp:2261`) and the next-known-bar rule (`next_in_later_period` `src/timeframe.cpp:2389-2390`) of `feed_calendar_mode` `src/timeframe.cpp:2125` | (a) A D / W / M bucket that one completion rule has closed is not closed again by a later bar of its period: that bar merges into the bucket, and the next period's first bar opens the next bucket without re-emitting it -- the invariant the intraday path already kept. Nor does a completion rule close a period while the next input bar the run holds still belongs to it; the aggregator's own period key decides, the key its boundary test splits on. Both read the run's input and period key alone: a session template that knows Monday to Friday, fed a venue's weekend session that the template does not declare, ends that week on its last input bar, and a bar with no known successor (a stream, the feed's end) keeps the template's rule, once | (b) None. Whether a bar is its period's last is a fact of the input the run already holds, and closing one period twice is a defect, not a convention: no venue publishes a period's bar twice. A switch would restate the input. Calibration: a private TradingView reference capture of such a week shows TradingView completing that week's bar once, on its last bar | `tests/test_calendar_bucket_closes_once.cpp` (kernel-only: a week with a weekend session, with and without the next bar, a Saturday session, a daily input, the regular-week, month-end and daily controls, and a bare host's `W` series delivering the week once) |
| A late-opening day's intraday grid: `native_late_day_opens` `include/pineforge/timeframe.hpp:482`, installed on each intraday evaluator by the feed store's rule (d) (`set_native_day_opens` `src/engine_aux_security.cpp:438`) and carried by the chart's partition (`NativeDayPartition::late_opens` `include/pineforge/timeframe.hpp:465`), read through `intraday_bucket` `src/timeframe.cpp:401` | (a) The venue's own daily bars date where each day opened. A daily stamp later than its session-day's day stamp and before that day's scheduled close, with no input bar of the day before it, is a day that traded late, and that day's intraday grid starts at it instead of the usual grid origin, the open a bucket boundary whatever the width (`75` too): a request evaluator's buckets, `session_intraday_bucket_open_ms` and `tf_change` alike. Every other day keeps the symbol's usual intraday grid. A second venue is driven by installing its own daily bars; the kernel holds no special-session calendar | (b) None: the policy knob is the authoritative-feed ruling's, installing the daily feed or not (`engine_aux_security.cpp`'s contract, now rule (d)), and a "grid anchor" field would restate the stamps the run installed. The alternative was a dated session-corrections input in the run spec: hash-visible spec surface and a calendar every host must curate, where the feed is already the venue's data. Calibration: on a venue's late-opening special session TradingView stamps that day's intraday bar, its `time()` readings and its `timeframe.change()` flag at the late open, as private TradingView reference captures show | `tests/test_intraday_grid_late_day_open.cpp` (kernel-only: which stamps open a day late -- a midnight- or close-stamped venue, an evening session after the close and a day the input shows trading do not; the `60` and `75` aggregators with and without the opens, and a finer feed that printed before the open; the chart partition's grid readers; a bare host's `60` series with `D` authoritative bars) |

### Generic calendar correction: rule 2 ruling

Owner-approved generic calendar correction (2026-09-29). The row answers the rule's two
questions: the mechanism, why it is generic, and why no knob is needed.

| Kernel capability | Generic mechanism | Why no platform knob is added | Executed witness |
|---|---|---|---|
| A daily bar the installed daily feed dates: `NativeExecutionConsumer::prepare_day_labels` `src/native_execution_consumer.hpp:1519`, called at the end of `begin_ready`, once every feed is installed (`prepare_day_labels` `src/native_execution_consumer.cpp:4431`) and read where a script interval resolves (`script_interval_resolved` `src/native_execution_consumer.cpp:3545`); a lookup by a moved label is its bar's own (`day_label_origin` `src/native_execution_consumer.cpp:3559`) | (a) The venue's own daily bars date its days. When an intraday input aggregates into `"D"` script bars and a daily feed is installed -- the feed store's (`set_native_security_feed`) or a declared series' authoritative bars -- each stamp labels the D bar holding the session instant it covers: the stamp itself inside a session, else the next session's open, the instant the store already keys the feed's bars by. Only the label moves; the bar's span, closes, successor and OHLCV stay the calendar's aggregate, and every lookup by the label -- the bar's open and close, its sub-bars on a magnified run, its execution anchors, its risk day and a C host's session day -- reads the bar's own interval and day, not the day before the stamp. A bar no stamp covers keeps the calendar's label, a bar two stamps cover takes the earlier, and a label never passes an input bar the run holds: a stamp with an input between it and its bar's calendar open labels nothing, so a label never follows its bar's first input nor precedes another bar's. A stamp at the calendar's own open changes nothing; a venue that dates its days elsewhere -- a stamp inside its session's break, or a late-opening special day -- is driven by installing its own daily bars, and the kernel holds no venue's day-stamp convention | (b) None: the policy knob is the authoritative-feed ruling's, installing the daily feed or not (`engine_aux_security.cpp`'s contract), exactly as W15's late opens are; a "day label" field would restate the stamps the run installed. No input moves without the feed, and a calendar input's labels (the venue's bars themselves) never move. Calibration: TradingView dates every order of a daily run backtested with the bar magnifier by the daily feed's stamp, not by the session open of the finer feed's aggregate (the TradingView tapes of a private fixture set and their twins with the magnifier off) | `tests/test_native_day_labels.cpp` (kernel-only: break stamps across a DST switch, the bar's open reading its close's interval and input slot, a magnified run's sub-bars, a declared series' authoritative bars, stamps at the open, a missing, a doubled and a late stamp, an input in the break before a stamp's bar, a late open, a daily, weekly and intraday script control, a reused host), `tests/test_native_c_api.c` (a C host's session day of a dated bar), `tests/test_daily_magnifier_tapes.cpp` (those tapes through the Pine adapter) |

## Boundary rules (for contributors)

1. TradingView/Pine parity for *new* work goes only in `src/source/` or in
   codegen — never add a new Pine-specific rule to the kernel. The kernel archive also carries
   the **generated-code language runtime**: the indicator library (`ta.hpp` and the `ta_*.cpp`
   units), the formatting library (`str_utils`), the language calendar functions
   (`session_time`), `math`, `matrix`, `series`, `window_sum` and the header-only `map`, `color`,
   `drawing` and `log`. Its functions implement Pine built-ins by definition, so the rule reads,
   for them: a new Pine built-in enters the kernel only through this runtime, and only when it
   passes the runtime's **admission test**. The function is a function of its inputs, the same
   for every venue. No kernel order, fill, settlement, margin or hash code calls it. Where two
   textbook conventions genuinely compete, the choice is a per-instance option, never a branch on
   the platform. Its calibration is recorded at the site. Section B's three category rows (the
   indicator library, the formatting library, the language calendar functions) apply the test
   and state their evidence.
2. The kernel changes only for a *generic* capability with a recorded ruling (e.g. per-lot
   excursion ownership, `owns_lot_excursions` `native_host.hpp:940`; the market-if-touched
   `fill_through` flag, `native_order.hpp:246-250`). **The test is not whether the word
   "TradingView" appears — a calibrated number has to say what calibrated it. The test is this
   pair, and both halves must pass:**
   - **(a) Mechanism.** Could a second, unrelated venue or platform be driven through this same
     surface by changing only *data*, a *spec field* or a *hook's answer*? Then the mechanism is
     generic. A rule that has to branch on "which platform" to be correct is not, and belongs in
     the adapter.
   - **(b) Knob.** Would spelling the alternative as an option put a **hash-visible** choice on
     the public surface for a decision the run has already made another way? Then the calibrated
     default *is* the contract, and the alternative belongs to the host, through a hook.

   A site that passes (a) and (b) belongs in the kernel **with its calibration recorded**: the
   comment names the pin that fixed the number, and the mechanism gets a row in
   "TradingView-calibrated kernel mechanisms" above. A site that passes (a) and fails (b) gets a
   hook, not a spec field. A site that fails (a) is the adapter's. This is the standard the R5
   waves actually applied — it is what ruled the authoritative-feed partition and the
   `SymInfo::type` vocabulary generic (design §2.ii rows s and t) while the per-order-kind tick
   rules and all of `strategy.risk.*` stayed adapter-side — and the section above accounts for
   every TradingView-justified kernel site against it, with no site left unruled. The count it
   ends with is re-taken by reading; no gate holds it.
3. Every kernel capability added for a bare host is **opt-in** — a new spec field, a new request
   kind, or a new virtual with an empty default — so the adapter never sets it and adapter runs
   stay byte-identical by construction (`docs/design/native-feature-parity.md` §3.1).
4. codegen emits translation + attachment, never runtime.
5. The residual TradingView-shaped state in `engine.hpp` is legacy to be *extracted into the
   adapter over time*, not a precedent to copy. The detached-comment and mask cleanup closed what was left of it in two
   ways. The **comment residue** — the four tabulated spans, 312 lines at `0a47cbf7`
   in the old `engine_orders.cpp`, `engine_run.cpp` and `engine.hpp` spans, every one of them describing a
   function the R5 lowerings deleted — is **deleted**, each span replaced by one sentence naming
   the live generic mechanism. The **last kernel state a host wrote**,
   `PyramidEntry::skip_entry_bar_high` / `_low`, is no longer written by any host: the excursion
   owner declares its lot's fill point and the kernel derives the flags (the row in "Kernel state
   the adapter sets" above). What rule 5 still covers is the *storage* of that pair, which is
   hashed and therefore cannot move before the next epoch.
6. A `NativeRunSpec` field the adapter does not declare is a decision, not an omission: the change
   that adds the field adds its row to "Kernel capabilities the Pine adapter does not declare" —
   native-only (with a native example and a test), adapter-policy or adapter-hook — and the change
   that makes `project()` declare a ruled field removes the row.
   `scripts/check_native_feature_rulings.py` fails either way until the table is true.

## Consequences

"Use the engine without Pine" means, on this tree: program against `NativeStrategyHost` in C++
**or** against `<pineforge/native_c_api.h>` in C, less the capabilities its 1.0 boundary table lists; link `PineForge::kernel`, which is a separately
buildable archive with no source-layer object in it; size with `Sized` or with your own terms;
let the kernel record the equity curve, the per-bar broker hashes and the open-position row, or
record them yourself; declare higher-timeframe series and an auxiliary finer feed in the run
spec; declare a margin model, a risk block and a price grid; and submit, replace, cancel, bracket
and trail through one request type. Eighteen example hosts do exactly that, each asserting its own
numbers in a gated CTest row, and the `kernel` profile of `scripts/ci_verify.py` runs the whole
suite with no adapter compiled.

What "without Pine" still does **not** mean:

- **Not feature-complete against Pine.** The migration map is
  `docs/pages/pine-to-native.md`; the namespace-by-namespace count is
  `docs/pine_v6_coverage_detail.md`. A native host has no `strategy.*` statement surface and
  none is planned: the kernel's surface is a run spec, a request and a hook.
- **Not TradingView-equivalent by construction.** Eleven kernel capabilities (twelve `NativeRunSpec` fields) sit outside the adapter declaration surface: nine are native-only or adapter-policy (`price_grid` with `grid_rounding`, `risk`, `max_abs_units`, `max_open_lots`, `initial_margin_fraction`, `report_open_position_at_end`, `open_bar_view`, `auxiliary_feed`, `quantity_tolerance`) and two are adapter-hooks (`calculate_unfinished_period`, `subscriptions`). Each has a ruling and an executed consumer: the ruling table above and design
  §3.6 / §3.7. Where the kernel's generic rule and TradingView's differ, the difference is
  measured and pinned, not papered over.
- **Not free of TradingView-calibrated numbers.** The calendars, the tick rounding and the
  indicator conventions carry numbers a TradingView tape fixed. Rule 2's amended test is what
  makes that legitimate, and "TradingView-calibrated kernel mechanisms" above is its account,
  site by site.
- **Accounted for by reading, not by a gate.** Section B rules every calibrated site, and the
  count it ends with classifies every comment line of the kernel's compile closure that names
  TradingView. No gate holds that count: a new comment is held by review. (The 312 lines of
  detached comment residue Section A lists are gone: the detached-comment and mask cleanup deleted them.)

The gates run in different places. `check_doc_anchors.py`, `check_doc_lint.py`,
`check_design_inventory.py`, `check_pine_to_native_coverage.py` and
`check_kernel_seam_rows.py` are binding `ci_preflight` stages. `check_kernel_residuals.py` runs in
the kernel profile and its CTest self-test; `check_native_feature_rulings.py` runs as CTest rows in
the profiles. `check_kernel_seam_rows.py` holds the inventory of kernel seams and adapter-written
kernel members, not their rulings: the mechanism rulings and rule 2's test remain the documented
review record.

## C-SURFACE-1.0 transport ruling (rule 2)

The C callback host is a generic transport for `NativeStrategyHost`. Its decision
snapshot presents the session tail to every callback table at the published
policy-hook length or later; the later lot-facts marker governs only that other
snapshot. This is the same information a C++ host receives, selected by a
published byte length rather than a venue or Pine rule. The marker must be zero,
the typed FX error word must stay four bytes, and a newly added FX error must
be named by the C translation before the kernel builds. None changes a request,
trade, durable field or hash value.

C-layer validation refusals clear presentation `last_error` text while leaving
the durable native failure record alone. Configure from a Running callback, or
from a Completed host's hash callback, is refused before it can mutate the
host; an ordinary configure between runs still follows the kernel's reuse
rule. Commands in `on_timeframe_bar` and `on_margin_call` follow the same
`commands_allowed()` guard as C++ commands. The C surface adds no platform
knob and no alternate matching rule. The previous-integration header test and the
pure-C refusal, callback and discriminator rows in `tests/test_native_c_api.c`
pin this ruling.
