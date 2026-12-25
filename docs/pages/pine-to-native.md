# PineScript to native C++ {#pine_to_native}

@tableofcontents

This page is for someone who already writes PineScript strategies and wants to
write the same strategy directly against the kernel — in C++ through
`pineforge::NativeStrategyHost`, or in C through the `strategy_native_*`
surface. No PineScript source, no codegen, no `src/source`.

Read **[Native engine](@ref native_engine)** first: it is the reference for the
lifecycle, the run spec, the request vocabulary and the C ABI contract. This
page is the translation layer on top of it — what each Pine strategy concept
becomes in C++ **and** in C, which runnable host demonstrates it, and where a
concept deliberately has no native counterpart.

## Coverage {#pine_to_native_coverage}

The 19 `strategy()` declaration parameters listed below, every `strategy.*` builtin, every
`request.*` form and every `barmerge.*` constant has a row below. Other Pine declaration
arguments (`title`, `overlay`, `max_lines_count` and the rest) are source or display
policy and carry no row here. The offered
set is not this page's opinion: the `strategy.*`, `request.*` and `barmerge.*`
rows come from the repository's own Pine v6 inventory,
`docs/pine_v6_coverage_detail.md`, and the
declaration parameters are the named arguments of the `strategy()` call, which
that inventory collapses into a single row.

| group | offered | covered | of which native | of which *none* |
| --- | ---: | ---: | ---: | ---: |
| `strategy()` declaration parameters | 19 | 19 | 15 | 4 |
| `strategy()` and the sizing constants | 7 | 7 | 6 | 1 |
| order commands and their constants | 16 | 16 | 16 | 0 |
| `strategy.risk.*` | 6 | 6 | 6 | 0 |
| account and report variables | 33 | 33 | 33 | 0 |
| `strategy.opentrades.*` | 15 | 15 | 15 | 0 |
| `strategy.closedtrades.*` | 20 | 20 | 19 | 1 |
| `request.*` and `barmerge.*` | 15 | 15 | 6 | 9 |
| **total** | **131** | **131** | **116** | **15** |

`offered == covered`: a *none* row is covered, not missing. It says the
kernel has no counterpart, names the reason, and names where the behaviour
lives instead — in the Pine adapter, in codegen, or in the host's own code.

Recount it yourself. The guard derives the offered set from the inventory and
the covered set from this page's own first table column, and fails when they
disagree:

```bash
python3 scripts/check_pine_to_native_coverage.py          # exit 0, prints the table's totals
python3 scripts/check_pine_to_native_coverage.py --list    # every token, with its verdict
```

## Why native {#pine_to_native_why}

A Pine strategy runs through two layers: the **adapter**
(`src/source`), which reproduces TradingView semantics down to its
rounding quirks, and the **kernel**, which matches triggers, prices fills,
books lots and settles. A native host talks to the kernel directly. What you
gain:

- **Your own decision model.** `on_native_bar` is an ordinary C++ member
  function (native_host.hpp:837). Any data structure, any library, any
  precomputation — no Pine type system, no series-of-everything.
- **Explicit setup.** One `NativeRunSpec` (native_run_spec.hpp:766) names the
  clock, instrument, account, fees and caps. Nothing is inferred from the bars
  and nothing comes from a chart.
- **Typed orders and typed outcomes.** A request is a value
  (`Request` native_order.hpp:544); its fate is a typed event — `AcceptedEvent`
  (native_order.hpp:1088), `ExecutionAppliedEvent` (native_order.hpp:1243),
  `MatchRejectedEvent` (native_order.hpp:1202), `CancelledEvent`
  (native_order.hpp:1134) — readable in order from `native_events`
  (native_host.hpp:1291).
- **Any language.** The same kernel drives from C through a callback table
  (`pf_native_callbacks_v1` native_c_api.h:2650), so a host in Rust, Go, Python or Zig needs no C++
  unless it needs a capability the 1.0 C surface does not spell (the 1.0 C boundary table,
  @ref native_engine).
- **One binary, no transpiler.** Link `libpineforge`, ship an executable or a
  loadable module.

What you give up, unless you ask for it: TradingView parity. TradingView's
behaviour is not always the generic one, and a native run starts with the generic
rule. Much of what TradingView does otherwise has a name that a run can switch on:
`ten_digit_money` for the account's money, and the words of `NativeOrderRules`
(`order_rules` in the run spec) for levels, trails, groups, margin calls and risk
limits. A script's run has all of these words on, `free_side_shut` only where the
symbol's `minmove` is even. What belongs to a script's calls stays in
the adapter, such as what a second call under the same ID does; §1 of
`native-feature-parity.md:42` marks those rows.

## How to read a row {#pine_to_native_how_to_read}

Each map below has five columns.

| column | what it holds |
| --- | --- |
| Pine | the spelling TradingView offers, exactly as the inventory spells it |
| C++ | the symbol a `NativeStrategyHost` uses, with its `path:line` |
| C | the same thing through `<pineforge/native_c_api.h>` or `<pineforge/pineforge.h>`, or `—` when the C surface has none |
| Runs in | a host under `examples/native/` that exercises it, or the test that pins it |
| Notes | the behaviour difference a Pine author would otherwise guess wrong |

A `none` in the C++ column is a **decision**, never a gap: it names why the
kernel does not have the concept and where the behaviour lives. The two
tables of these decisions are ADR-0001's "Kernel capabilities the Pine adapter
does not declare" and the design record's §3.6
(`docs/design/native-feature-parity.md`); both are held against the tree by
`scripts/check_native_feature_rulings.py`.

Every example named here is a CTest row: `ctest --test-dir build -R example_`
runs all of them, and each fails on a nonzero exit, a signal or a
missing summary line (examples/native/run_example.cmake:1).

@anchor pine_to_native_map
## The `strategy()` declaration {#pine_to_native_map_declaration}

A Pine script declares its broker once, in the `strategy()` call, and inherits
the rest from the chart. A native host declares *everything* in one
`NativeRunSpec` (native_run_spec.hpp:766) applied by `configure_native`
(native_host.hpp:1120); a C host sends `pf_native_run_spec_v1`
(pineforge.h:535) plus `pf_native_run_spec_ext_v1` (native_c_api.h:2421)
through `strategy_configure_native_ext_v1` (native_c_api.h:3411). Setup is
atomic: `Ready` → begin → `Completed`, and an incomplete value is refused
rather than defaulted.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy()` | `NativeRunSpec` native_run_spec.hpp:766 | `pf_native_run_spec_v1` pineforge.h:535 | `hello_kernel.cpp` / `hello_kernel_c.c` | One atomic setup value. `validate_native_run_spec` native_run_spec.hpp:1197 names the offending field before a run begins. |
| `initial_capital` | `initial_capital` native_run_spec.hpp:792 | `initial_capital` pineforge.h:541 | `hello_kernel.cpp` | Required, positive. A script may declare 0; a native run may start with 0 when it sets `allow_zero_capital` native_run_spec.hpp:925. |
| `currency` | `account_fx` native_run_spec.hpp:794 | `account_fx` pineforge.h:541 | `native_fx_roll_strategy.cpp` | Pine declares the account currency; a native host supplies the rate from quote to account. The native instrument field `currency` native_run_spec.hpp:783 is the quote code. |
| `commission_type` | `NativeFeeKind` native_run_spec.hpp:25 | `fee_kind` pineforge.h:542 | `native_open_lots_strategy.cpp` | `Percent`, `CashPerUnit`, `CashPerExecution` — the same three TradingView offers. |
| `commission_value` | `fee_value` native_run_spec.hpp:800 | `fee_value` pineforge.h:542 | `native_open_lots_strategy.cpp` | Worked out per execution by the account, `fee_for` include/pineforge/order_money.hpp:553. A cash-per-execution ticket is split by units over every slice of that execution. |
| `slippage` | `slippage_ticks` native_run_spec.hpp:796 | `slippage_ticks` pineforge.h:542 | `native_price_grid_strategy.cpp` | `fill_price` src/order_machine.cpp:1853-1864 adds or subtracts `ticks * price_tick`. A script's fill starts on the nearest tick, as a native one does with `price_grid` `QuantizeFills`. |
| `process_orders_on_close` | `NativeCloseExecution` native_run_spec.hpp:40 | `close_execution` pineforge.h:543 | `native_open_lots_strategy.cpp` | `AfterCalculation` emits the post-calculation close point (`closing_round` native_execution_consumer.cpp:2799-2807), so a request submitted in bar *k*'s calculation can fill at bar *k*'s own close. An order at a price does so only with `order_rules.priced_orders_on_close`, as a script's does, or in a run fed by prints. |
| `pyramiding` | `max_open_lots` native_run_spec.hpp:808 | `max_open_lots` pineforge.h:545 | `native_open_lots_strategy.cpp` | Caps surviving+new physical lots (`MaxOpenLots` native_order_link.cpp:526). The link sets `entries` from `pyramiding` src/source/order_link.cpp:38. The machine checks `cap` src/order_machine.cpp:3522-3525 against the projected book. ADR-0001 compares the earlier adapter count with the native limit under `max_open_lots`. |
| `default_qty_type` | `Sized` native_order.hpp:172 with `CashValue` native_order.hpp:137 or `EquityFraction` native_order.hpp:143 | `PF_NATIVE_INTENT_SIZED` native_c_api.h:365 with `size_basis` native_c_api.h:2234 | `native_sized_report_strategy.cpp` | The size is a property of the *request*, not of the run: a native host may size one order by cash and the next by equity fraction. `Transact` native_order.hpp:89 is the fixed-units form. Pine itself has no per-call `qty_type` — TradingView's compiler refuses one — so a script's `strategy.entry(qty = ...)` is always units; the source layer's typed per-call entry, which only generated or C++ callers reach, converts its money exactly as the declared default does. |
| `default_qty_value` | the basis's own scalar: `CashValue::cash` native_order.hpp:138, `EquityFraction::fraction` native_order.hpp:144 | `intent_value` native_c_api.h:2238 | `native_sized_report_strategy.cpp` | `SizeTime` native_order.hpp:152 chooses *when* the basis resolves and `SizePrice` native_order.hpp:160 *which* price it converts at; both compose. |
| `calc_on_order_fills` | `NativeCalculationTrigger` native_run_spec.hpp:111 | `calculation` native_c_api.h:2432 | `native_calc_on_fills_strategy.cpp` | `EachStopWithFills` has TradingView's count of calculations: one for all the fills of a stop, and only the closing one where the bar closes. `EachFill` calculates behind each fill, before the next order is taken. Both are bounded by `max_recalculations_per_point` native_run_spec.hpp:861. A market order that such a calculation sends waits for the next opening, or with `AfterCalculation` for the bar's close. With `order_rules.market_trades_on_the_way` it trades at the stop itself, as a script's does: at the open, the high or the low. TradingView's script-state rollback stays in the adapter. |
| `calc_on_every_tick` | `NativeCalculationTrigger` native_run_spec.hpp:111 | `calculation` native_c_api.h:2432 | `native_calc_on_fills_strategy.cpp` | `EachPoint` calculates at every modeled point of the delivered path and at every observed print. In a stream, `on_native_tick` native_host.hpp:822 is one call per accepted realtime print whatever the events are. Where a feed marks prices, `native_stream_marks` native_host.hpp:1395 lets a program calculate at the marks alone, as such a script does. |
| `margin_long` | `NativeMarginModel::initial_long` | `margin_initial_long` | `native_margin_strategy.cpp` | Opening fraction for the long side. Set `maintenance_long` separately for liquidation. |
| `margin_short` | `NativeMarginModel::initial_short` | `margin_initial_short` | `native_margin_strategy.cpp` | Opening fraction for the short side. Set `maintenance_short` separately for liquidation. |
| `close_entries_rule` | none — a native close names the lots it closes | — | `native_selected_strategy.cpp` | Pine picks FIFO or ANY for the whole script. A native reduce is explicit instead: `BindOpening` native_order.hpp:435 closes one opening's lots, `BindOpenings` native_order.hpp:499 a chosen set, a bare `Reduce` native_order.hpp:230 the book in FIFO order. The adapter keeps the run-level rule (`close_entries_rule` pine_adapter.hpp:114). |
| `backtest_fill_limits_assumption` | `limit_fill_penetration_ticks` native_run_spec.hpp:891 | `limit_fill_penetration_ticks` pineforge.h:546 | `tests/test_limit_fill_penetration.cpp` | With a positive tick size, a limit needs a price at least *n* ticks below a buy limit or above a sell limit. Zero allows a touch. A script needs the distance at every price (`limit_distance` src/order_machine.cpp:1866-1873). A native run needs it at a bar's opening only with `limit_distance_at_opening` native_run_spec.hpp:243, and in a run with smaller bars or a made path only with `limit_distance_with_smaller_bars` native_run_spec.hpp:246: by default an opening that has reached the limit trades it at that price. A crossing during a move books the limit price (`booking` src/order_machine.cpp:1191-1207). For what the fill brings, a script's bar goes on from the price at which the distance was met, a native run's from the limit's level, unless `way_on_from_distance` native_run_spec.hpp:372 is on. An order can go without the distance: a native limit with `Limit::fill_through` or `Limit::ignore_penetration` trades at a touch (`touches` src/native_order_link.cpp:157-160), and so does a native stop-limit after its stop, unless `limit_distance_behind_stop` native_run_spec.hpp:342 is on. In Pine the same *n* holds for entries, plain orders, exits and activated stop-limits (`backtest_fill_limits_assumption` src/source/pine_adapter.cpp:472-474, src/source/order_link.cpp:173). |
| `use_bar_magnifier` | `IntrabarPath` native_run_spec.hpp:516 | `intrabar_kind` native_c_api.h:2475 | `tests/test_native_calc_timing.cpp` | The host owns the lower bars, as `lower_tf` native_run_spec.hpp:535 or `synthesized` native_run_spec.hpp:549. The C magnifier arguments of `run_backtest_full` pineforge.h:658-666 configure a *compiled Pine strategy*, never a native host; its lower bars are TradingView's own intrabars, built from the finer feed at TradingView's table's timeframe (2 minutes on a 15-minute chart) and owned by the chart bar holding their last minute (`tradingview_magnifier_bars` magnifier_intrabars.hpp:71, @ref magnifier_intrabars). Where the chart opens or closes at another price than its lower bars, a script's orders trade at that price too, a native run's only with `order_rules.chart_open_and_close_trade`. |
| `fill_orders_on_standard_ohlc` | none — the kernel matches the bars you feed it | — | — | TradingView's switch exists because a Heikin-Ashi chart's candles are not the traded prices. A native host feeds the standard OHLC it wants matched, and derives any transformed series itself. |
| `max_bars_back` | none — a native host owns its own history | — | `hello_kernel.cpp` | Pine infers a buffer length for every series. You choose the capacity of `pineforge::Series<T>` series.hpp:1442-1450. Once the ring is full, each `push_front` replaces the oldest value (series.hpp:1331-1350). |
| `risk_free_rate` | none — the ratio is a report field with TradingView's fixed rate | `sharpe_monthly` pineforge.h:279 | `native_sized_report_strategy.cpp` | `pf_metrics_t::equity.sharpe_monthly` and `pf_metrics_t::equity.sortino_monthly` (`sortino_monthly` pineforge.h:285) use a fixed 2 %/yr, the TradingView default; nothing in the kernel takes a declared rate. In v0.13.1, the last 0.x release, they were spelled `sharpe_tv` / `sortino_tv`; v1.0.0 renames them at the same offsets, and the serialized report keys stay `sharpe_tv` / `sortino_tv`. A host that needs another rate computes it from `pf_report_t::equity_curve`. |

### The feed-shape and presentation policies Pine has no word for

These have no Pine spelling at all, so they carry no row above; they are here
because a host that ports a Pine strategy will meet them.
`NativeSlotLabelPolicy` native_run_spec.hpp:456 and `NativeFeedTolerance`
native_run_spec.hpp:477 admit a provider feed whose bar labels or values are
not canonical; `NativePathOrder` native_run_spec.hpp:467 forces the intrabar
O→H/L→C leg order for path-dependent probing; `NativeAbortReporting`
native_run_spec.hpp:48 makes a cooperative abort a quiet status instead of an
error. All four reach C through `PF_NATIVE_SPEC_EXT_FEED_POLICY`
native_c_api.h:874. A chart has a bar only where something traded; a native run
fed by prints also has one for each quiet interval in trading hours, unless
`quiet_interval_bars` native_run_spec.hpp:913 is `false` (C:
`PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS` native_c_api.h:899). Where the account's
rate changes in time, a chart keeps the rate of a bar's opening to that bar's
end; a native run gives each price the rate of its own moment, unless
`account_fx_at_bar_open` native_run_spec.hpp:920 is `true` (C:
`PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN` native_c_api.h:908). A script's
account rounds money to ten significant digits and sees each print on its nearest
tick, and its sizes are their counts of `1e-8` units times `1e-8`; a native run
rounds no money, takes each print as it is and reads a size as the
`double` next to its decimal, unless
`ten_digit_money` native_run_spec.hpp:940 is `true` (C:
`PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY` native_c_api.h:914).


## Design §1 inventory crosswalk {#pine_to_native_inventory}

Every design inventory ID has one row here. Existing mappings point to the tables above;
source-only features state why a native counterpart does not exist.

| ID | mapping or truthful disposition |
| --- | --- |
| OL1 | Mapped by the migration table above. |
| OL2 | Mapped by the migration table above. |
| OL3 | Native `replace` and `cancel` are the generic live-order amendment and withdrawal operations described above. |
| OL4 | Mapped by the migration table above. |
| OL5 | Native `Capacity` (`ImmediateRemaining`) and `Remaining` provide the generic residual-quantity contract. A native order fills whole; a per-point capacity is not offered. |
| OL6 | Mapped by the migration table above. |
| OL7 | Mapped by the migration table above. |
| OL8 | Mapped by the migration table above. |
| OL9 | Mapped by the migration table above. |
| OL10 | Mapped by the migration table above. |
| OL11 | Mapped by the migration table above. |
| OL12 | Mapped by the migration table above. |
| OL13 | Native counterpart: requests with the same `Request::batch` number have their turn together, purchases before sales, as a script's orders do. Without a number they go one at a time, in the order of their calls. |
| OL14 | No native counterpart: when an exit of a script sleeps and wakes is a rule of the script's calls (rules 7 to 10 in `docs/order-machine.md`). |
| TR1 | Mapped by the migration table above. |
| TR2 | Mapped by the migration table above. |
| TR3 | Mapped by the migration table above. |
| TR4 | Native `replace(..., ReplaceOptions{retain_trigger_state=true})` retains a trail extreme; Pine re-issue policy remains adapter-owned. |
| TR5 | Mapped by the migration table above. |
| SZ1 | Mapped by the migration table above. A script's explicit quantity is cut down to whole steps of the symbol (rule 18 in `docs/order-machine.md`). |
| SZ2 | Native counterpart: `resolve_execution_terms` / `HostSized` lets a host override resolved terms; Pine has no declaration parameter for this hook. |
| SZ3 | Mapped by the migration table above. |
| SZ4 | Mapped by the migration table above. |
| SZ5 | Mapped by the migration table above. |
| SZ6 | Mapped by the migration table above. |
| SZ7 | Native counterpart: `quantity_grid` is a generic run-spec quantity step; Pine exposes no equivalent declaration parameter. |
| SZ8 | Mapped by the migration table above. |
| SZ9 | Mapped by the migration table above. |
| SZ10 | Native counterpart: `ten_digit_money` rounds the account's money to ten significant digits, as a script's account does. It is off by default. |
| SZ10a | Native counterpart: `order_rules.money_at_call` asks for an opening's money at its call and keeps the highest price that the equity carries, as a script's order does. It is off by default. |
| SZ11 | No separate native counterpart: Pine quantity floors are adapter policy; native `quantity_grid` is the generic knob. With a declared quantity step, the quantity of a script's `strategy.close` or `strategy.exit` is cut down to whole steps. One below a step counts as missing: the call then takes its `qty_percent`, or everything in its scope. A close for more than its scope holds closes all of it (rules 7 and 10 in `docs/order-machine.md`). |
| SZ12 | No separate native counterpart: which exit gets which units of a lot is a rule of the script's calls (rule 10 in `docs/order-machine.md`). |
| MG1 | Mapped by the migration table above. |
| MG2 | Mapped by the migration table above. |
| MG3 | Mapped by the migration table above. |
| MG4 | Mapped by the migration table above. |
| MG5 | Mapped by the migration table above. |
| MG6 | Mapped by the migration table above. |
| MG7 | Mapped by the migration table above. |
| MG8 | Mapped by the migration table above. |
| MG9 | Mapped by the migration table above. |
| MG10 | Mapped by the migration table above. |
| MG11 | Mapped by the migration table above. |
| MG12 | Mapped by the migration table above. |
| MG13 | Mapped by the migration table above. |
| MG14 | Mapped by the migration table above. |
| MG15 | Native counterparts: `ten_digit_money`, and in `order_rules` the words `margin_call_whole_unit`, `margin_call_without_level`, `looks_after_each_lot` and `account_closes_wait`. All are off by default. |
| MG16 | No native counterpart: the historical market-admission journal has been removed. |
| CT1 | Mapped by the migration table above. |
| CT2 | Mapped by the migration table above. |
| CT3 | Mapped by the migration table above. |
| CT4 | Mapped by the migration table above. |
| CT5 | Mapped by the migration table above. |
| CT6 | Mapped by the migration table above. |
| CT7 | Mapped by the migration table above. |
| CT8 | Mapped by the migration table above. |
| CT9 | Mapped by the migration table above. |
| CT10 | Mapped by the migration table above. |
| CT11 | Mapped by the migration table above. |
| HT1 | Mapped by the migration table above. |
| HT2 | Mapped by the migration table above. |
| HT3 | Mapped by the migration table above. |
| HT4 | Mapped by the migration table above. |
| HT5 | Mapped by the migration table above. |
| HT6 | No separate native counterpart: a host can use `TimeframeAggregator` as the documented self-aggregation recipe. |
| FP1 | Mapped by the migration table above. |
| FP2 | Mapped by the migration table above. |
| FP3 | Mapped by the migration table above. |
| FP4 | Mapped by the native price-grid examples and the `price_grid` discussion above. |
| FP5 | Mapped by the native price-grid examples and the `price_grid` discussion above. |
| PG | No native counterpart for the Pine per-order-kind grid waiver; the generic `NativePriceGrid` row is above. |
| FP6 | Mapped by the migration table above. |
| FP7 | Mapped by the migration table above. |
| RP1 | Mapped by the migration table above. |
| RP2 | Mapped by the migration table above. |
| RP3 | Mapped by `NativeReportPolicy::KernelRecorded` and `KernelRecordedAtHostMarks` in the report section. |
| RP4 | Mapped by the migration table above. |
| RP5 | Mapped by `report_open_position_at_end` and the shared range-end row producer above. |
| RP6 | Mapped by the migration table above. |
| RP7 | Native live order-action events exist in the stream API; there is no Pine builtin or separate migration target. |
| RP8 | Mapped by the continuation-hash and event-retention discussion in the native-engine reference. |
| RP9 | Native counterpart: broker-state hash recording is an engine/C ABI extension; Pine has no equivalent builtin. |
| RP10 | Native counterpart: `hash_host_extension` is the generic host-state hash seam; Pine has no equivalent builtin. |
| OT1 | No native counterpart: native hosts pass constructor/run parameters; Pine `input.*` is codegen/source state. |
| OT2 | Mapped by the migration table above. |
| OT3 | Mapped by `pineforge::ta`, `Series` and the indicator/history section above. |
| OT4 | Mapped by `request_abort` and `NativeAbortReporting` in the lifecycle section above. |
| OT5 | Mapped by the C configuration, stream and FX sections above. |
| OT6 | Mapped by the migration table above. |
| OT7 | Mapped by the session-day rows (`session.ismarket`, `session.isfirstbar`, `session.islastbar`) above. |
| OT8 | No native counterpart: live-tail and probe-suppress flags are Pine harness controls behind the source host. |

## Sizing constants and the default quantity {#pine_to_native_map_sizing}

If cutting a size to whole steps leaves half a unit (`0.000000005`), a script rounds it up to one unit (`0.00000001`), but a native program refuses that explicit half unit.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy.fixed` | `Transact` native_order.hpp:89 | `PF_NATIVE_INTENT_TRANSACT` native_c_api.h:359 | `hello_kernel.cpp` | Signed units, the default native sizing: `> 0` long, `< 0` short. |
| `strategy.cash` | `CashValue` native_order.hpp:137 | `PF_NATIVE_SIZE_BASIS_CASH` native_c_api.h:389 | `native_sized_report_strategy.cpp` / `native_fee_reserve_strategy.cpp` | `units = cash / (price * point_value * fx)`. A fixed cash amount pays commission on top. The example buys 47 shares that way and 46 with `Sized::reserve_percent_fee`, and checks the fee each leg pays. |
| `strategy.percent_of_equity` | `EquityFraction` native_order.hpp:143 | `PF_NATIVE_SIZE_BASIS_EQUITY_FRACTION` native_c_api.h:390 | `native_sized_report_strategy.cpp` | A fraction of the marked equity at the sizing point: `0.10` is ten percent, never `10`. |
| `strategy.long` | `Side::Long` native_order.hpp:113 | `PF_NATIVE_SIDE_LONG` native_c_api.h:383 | `native_selected_strategy.cpp` | For `Transact` it is the sign of `signed_units` order_action.hpp:646; `Sized::side` native_order.hpp:173 and `HostSized::side` native_order.hpp:123 name it explicitly. |
| `strategy.short` | `Side::Short` native_order.hpp:113 | `PF_NATIVE_SIDE_SHORT` native_c_api.h:384 | `native_selected_strategy.cpp` | Same. |
| `strategy.default_entry_qty()` | none — the kernel has no declaration-level default quantity | — | `native_sized_report_strategy.cpp` | Every native request carries its own size, so there is no run-level default to read back. The adapter keeps Pine's (`default_qty_value` pine_adapter.hpp:68), and `strategy_set_override` pineforge.h:705 overrides it for a compiled Pine strategy. |

`HostSized` native_order.hpp:121 is the sixth intent and the escape hatch: the
host answers the units itself from `resolve_execution_terms`
(native_host.hpp:897), which sees the kernel-resolved quantity as the facts'
`RemainingUnits` native_order.hpp:615 and may return its own. In C a
`PF_NATIVE_INTENT_HOST_SIZED` native_c_api.h:364 order is a close: a cohort
close, or a Book-scoped `WAIT_FOR_APPLIED` child. The host answers its units
from `on_close_units` native_c_api.h:2721. Supplying opening units or replacing
the kernel's own `Sized` or `ScopeFraction` units with a host quantity remains
C++-only.

## Orders {#pine_to_native_map_orders}

Everything here is one call: `submit` native_host.hpp:1142, or `submit_market`
native_host.hpp:1156 for the market-only shorthand, which *refuses* non-market
extras rather than dropping them. `submit` returns a `RequestHandle`
native_order_identity.hpp:173; keep it, it is the order id. In C the same call
is `strategy_native_submit_v1` native_c_api.h:2920 over a
`pf_native_request_v1` native_c_api.h:2225.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy.entry()` | `Request` native_order.hpp:544 carrying `Transact` native_order.hpp:89 | `strategy_native_submit_v1` native_c_api.h:2920 | `native_market_strategy.cpp` | Pine's entry *reverses* an opposite position; `Transact` does not. Spell the reversal explicitly with the row below. |
| `strategy.order()` | the same `Request` native_order.hpp:544 | `strategy_native_submit_v1` native_c_api.h:2920 | `native_market_strategy.cpp` | `strategy.order` is the non-reversing entry, so it maps 1:1 with no caveat. |
| `strategy.exit()` | `submit_bracket` native_toolkit.hpp:164 over a `BracketSpec` native_toolkit.hpp:41 | `strategy_native_submit_v1` native_c_api.h:2920 per leg | `native_bracket_strategy.cpp` | The full bracket is described below in [Brackets](@ref pine_to_native_brackets). |
| `strategy.close()` | `Reduce` native_order.hpp:230 with `OwnerOpenedUnits` native_order.hpp:201 and `BindOpening` native_order.hpp:435 | `PF_NATIVE_REDUCE_OWNER_OPENED` native_c_api.h:371 with `PF_NATIVE_OWNER_BIND_OPENING` native_c_api.h:481 | `native_selected_strategy.cpp` | Closes the lots one opening produced. The cycle comes from `ExecutionAppliedEvent::cycle_after` native_order.hpp:1267. A fractional close is `ScopeFraction` native_order.hpp:217 — `qty_percent = 50` is `fraction = 0.5`, with `ScopeClaim` native_order.hpp:205 and `ScopeBasis` native_order.hpp:212 saying whether siblings are netted and when the scope is measured. On a `quantity_grid` a fraction below 1 is floored onto the grid, and `qty_percent = 100` (`fraction = 1`) of the gross scope, settled in one fill, closes the whole scope unfloored. |
| `strategy.close_all()` | `Flatten` native_order.hpp:84 | `PF_NATIVE_INTENT_FLATTEN` native_c_api.h:357 | `hello_kernel.cpp` / `hello_kernel_c.c` | The whole book, in one settlement cycle. |
| `strategy.cancel()` | `cancel_where` native_host.hpp:1232 with `NativeRequestField::Label` native_host.hpp:598 | `strategy_native_cancel_where_v1` native_c_api.h:3031 | `native_trail_risk_strategy.cpp` | Native `cancel_where` withdraws the live requests whose `Request::label` native_order.hpp:546 is that id and answers how many. The other members of a selected order's cancel group keep working. In Pine, withdrawing a resting entry or order also withdraws its cancel group, even on a later bar. `cancel` native_host.hpp:1193 is the single-request form for a host that kept the handle. |
| `strategy.cancel_all()` | `cancel_all` native_host.hpp:1220 | `strategy_native_cancel_all_v1` native_c_api.h:3010 | `native_trail_risk_strategy.cpp` | Neither field is indexed: every form walks the live book once. A `PendingUntilArmed` native_order.hpp:384 child is absent from `native_working_requests` native_host.hpp:1209 before its arm, and all three cancels still address it. |
| `strategy.oca.cancel` | `GroupEffect::Cancel` native_order.hpp:524 | `PF_NATIVE_GROUP_CANCEL` native_c_api.h:495 | `native_bracket_strategy.cpp` | Membership is `Member` native_order.hpp:529 inside `Group` native_order.hpp:534. Give each order a `cohort` of its own: members with the same one leave each other alone. A market order is a member like any other order; in Pine it is in no group. In Pine one name under two types is two groups. A native group is its number alone, unless `order_rules.group_ends_other_side` is on, so give each type a number of its own. |
| `strategy.oca.reduce` | `GroupEffect::Reduce` native_order.hpp:524 | `PF_NATIVE_GROUP_REDUCE` native_c_api.h:496 | `tests/test_native_resting_group_contract.cpp` | A native fill takes its units off every other order of the group, whatever its side; an order for everything stays. In Pine, a fill lowers the orders on its side and cancels those on the opposite side; so does a native one with `order_rules.group_ends_other_side`. Withdrawing an order leaves its peers alone. |
| `strategy.oca.none` | `NoGroup` native_order.hpp:525 | `PF_NATIVE_GROUP_NONE` native_c_api.h:489 | `hello_kernel.cpp` | The default: no group, no sibling effect. |
| `strategy.direction.all` | `NativeOpenDirections::Both` native_run_spec.hpp:88 | `allowed_open_directions` pineforge.h:543 | `native_risk_limits_strategy.cpp` | The default. |
| `strategy.direction.long` | `NativeOpenDirections::Long` native_run_spec.hpp:86 | `allowed_open_directions` pineforge.h:543 | `tests/test_native_run_spec.cpp` | An opening the direction forbids is refused with `OpeningDirection` native_order_link.cpp:524. |
| `strategy.direction.short` | `NativeOpenDirections::Short` native_run_spec.hpp:87 | `allowed_open_directions` pineforge.h:543 | `tests/test_native_run_spec.cpp` | Same, the other way. |
| `strategy.commission.percent` | `NativeFeeKind::Percent` native_run_spec.hpp:26 | `fee_kind` pineforge.h:542 | `native_sized_report_strategy.cpp` | `fee_value` is the percent itself: 0.1 charges 0.1 % of the fill's value in account currency. The value has the sign of the price, so below zero the fee is a credit. |
| `strategy.commission.cash_per_contract` | `NativeFeeKind::CashPerUnit` native_run_spec.hpp:27 | `fee_kind` pineforge.h:542 | `tests/test_native_selected_requests.cpp` | Account currency per unit. |
| `strategy.commission.cash_per_order` | `NativeFeeKind::CashPerExecution` native_run_spec.hpp:28 | `fee_kind` pineforge.h:542 | `native_open_lots_strategy.cpp` | One ticket per execution, split by units over every slice that execution touches — the closed rows and, for a reversal, the lot it opens. |

One more order concept Pine has no word for, and it is generic:
`ReverseTo` native_order.hpp:108 is one exact signed target reached in one
ticket and one settlement cycle — the explicit form of Pine's implicit
reversal. It needs a position on the other side when it trades. A native order
fills whole, as Pine's orders do; a per-point
capacity is not offered. Amending a live order is `replace` native_host.hpp:1171-1173, which emits
`ReplacedEvent` native_order.hpp:1106 and can carry the predecessor's live
trigger state forward through `ReplaceOptions` native_order.hpp:364-368 -- or keep
its handle, or carry a close's book binding, from C++ only. Its C
spelling is `strategy_native_replace_v1`, or `strategy_native_replace_ext_v1`
when a rejection's `RequestRejectReason` native_order.hpp:907 matters.

### Triggers {#pine_to_native_triggers}

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `limit=` | `Limit` native_order.hpp:248 | `PF_NATIVE_TRIGGER_LIMIT` native_c_api.h:412 | `native_calc_on_fills_strategy.cpp` | `fill_through` native_order.hpp:250 makes it market-if-touched: the level gates when the request becomes executable, and the fill is no longer bounded by it. |
| `stop=` | `Stop` native_order.hpp:258 | `PF_NATIVE_TRIGGER_STOP` native_c_api.h:413 | `native_price_grid_strategy.cpp` | Stop-limit is `StopLimit` native_order.hpp:264. |
| `trail_points` | `FromOwnerFill{+ticks, true}` native_order.hpp:328 | `anchor = PF_NATIVE_ANCHOR_FROM_OWNER_FILL`, `anchor_offset = ticks`, `anchor_offset_in_ticks = 1` native_c_api.h:2249 | `native_bracket_strategy.cpp` | Pine points are the arm distance from the entry, in ticks. That is the anchor and not `TrailTicks`, the ride distance. The anchor has a sign: for a short write `-ticks`. |
| `trail_offset` | `TrailTicks` native_order.hpp:270 (resolved into `Trail::offset` native_order.hpp:301) | `p1 = ticks`, set `trail_offset_in_ticks` to 1 at native_c_api.h:2247 | `native_trail_risk_strategy.cpp` | Pine offset is the ride distance behind the running best, also expressed in ticks. Pine drops a part of a tick and `TrailTicks` counts it, so hand over whole ticks. Pine's zero trades where the trail starts: a `Limit` with `fill_through` at the start price does that. A native trail with a distance of zero rides the best price, and the first price beyond it trades, unless `order_rules.trail_meets_at_best` is on; one below zero is refused with `InvalidTrigger`. |
| `trail_price` | `Trail::arm_price` native_order.hpp:302 | `trail_has_arm_price` native_c_api.h:2248 | `native_trail_risk_strategy.cpp` | The absolute level the trail arms at. Read the live projection with `trail_state` native_host.hpp:1003 (C: `strategy_native_trail_state_v1` native_c_api.h:3287). The kernel compares `arm_price` with the price as it is; with `QuantizeFillsAndTriggers` it goes by ticks, as a script's start does. The running best starts at `arm_price` where the bar's way crosses it, else at the print that arms the trail. `Trail::best_seed` native_order.hpp:304 lets it start at a better price. |

`limit=` and `stop=` are listed once here rather than once per command,
because a native trigger is a property of the `Request` native_order.hpp:544
and applies to every intent.

### Brackets {#pine_to_native_brackets}

`strategy.exit(from_entry=…, profit=…, loss=…, trail_points=…)` is the one
Pine call with no single native counterpart, because it is four decisions at
once. Natively they are separate and each is nameable:

- **Placed before the entry has a price.** Each leg is a child with
  `WaitForApplied` native_order.hpp:426 naming the parent, and a
  `FromOwnerFill` native_order.hpp:328 anchor instead of an absolute level. The
  trigger's own level field is then left **unwritten**: the `0.0` a
  `Limit::price` / `Stop::price` already defaults to, and an absent
  `Trail::arm_price` — or that same `0.0` — for a trail. Writing any other
  level is refused, because the arm would overwrite it. Acceptance converts
  tick offsets to price units. At the parent's fill the kernel offers
  `fill + offset`, rounded as the anchor says, to `resolve_anchored_level`
  native_host.hpp:928. Returning `nullopt` stores that level, and `ArmedEvent`
  native_order.hpp:1342 shows it.
- **Invisible until armed.** `NativeArmVisibility::PendingUntilArmed`
  native_order.hpp:384 keeps the legs out of `native_working_requests`
  native_host.hpp:1209 until the fill, like Pine's pending exit and like a
  broker that shows no working child before the parent trades.
- **First match.** With `NativeArmFirstMatch::AfterArmPrint` native_order.hpp:402
  the leg sees only the way behind the price at which its entry trades. On the
  rest of that way a level is met only where the price comes to exactly that
  level (*First match* in @ref native_engine).
- **What it closes.** `NativeArmScope::Book` native_order.hpp:417 binds the leg
  to the whole position the fill left, later same-id adds included, instead of
  only the lot its owner opened; `qty_percent=100` is
  `Reduce{OwnerOpenedUnits{}}` native_order.hpp:230, bound at the arm.
- **One-cancels-all.** `Member` native_order.hpp:529 with `GroupEffect::Cancel`
  native_order.hpp:524 makes the take-profit and the stop-loss exclusive, if each
  has a `cohort` of its own.

`submit_bracket` native_toolkit.hpp:164 places the three legs of a
`BracketSpec` native_toolkit.hpp:41 in one call and hands back a
`BracketReceipt`, which reports **every** leg: beside the handle it rests
under, a `BracketLegOutcome` saying whether the leg was never requested, never
submitted (no allocated parent), accepted, or refused with the kernel's own
`RequestRejectReason`. Pine drops a leg it cannot place without telling the
script; a native host reads `every_requested_leg_accepted()`.
`native_bracket_strategy.cpp` is the runnable version.

`native_toolkit::OrderBook<Key>` native_toolkit.hpp:315 is the same idea for a
host that keeps its own key → handle book (replace, re-price, forget) instead
of a predicate, and it reports the kernel verbatim too:
`submit_or_replace_outcome` answers an `OrderBookAction` — `Replaced`,
`ReplaceRejected`, `SubmitAccepted`, `SubmitRejected` — beside the
`ReplaceResult` and `SubmitResult` of every command that actually reached the
kernel, and `cancel_outcome` says whether a cancel was commanded at all. Pine's
`strategy.cancel` tells a script neither. In C
each leg is its own `strategy_native_submit_v1` native_c_api.h:2920 with
`PF_NATIVE_OWNER_WAIT_FOR_APPLIED` native_c_api.h:480, and its `first_match`
and `scope` are the request's `arm_first_match` / `arm_scope`
native_c_api.h:2306-2307, so a C bracket child arms after its parent's print or over
the whole book exactly as a C++ one does.

A script's own exits don't take this way. The Pine adapter hands them to the order
machine as they were called, and every lot gets its own when it opens (rules 10 to
12 in `docs/order-machine.md`).

## Risk limits {#pine_to_native_map_risk}

Pine's `strategy.risk.*` are per-bar statements. Natively they are one opt-in
block, `NativeRiskLimits` native_run_spec.hpp:442, declared before the run and
measured at three points of every script bar: its open, its own close
calculation, and behind each fill (`order_rules` can choose other moments for
the day's loss and the drawdown). A breach does what `NativeRiskAction` native_run_spec.hpp:406
says — refuse openings, or refuse them and close the whole position, at once
and at the price of the breach, or at its turn with `order_rules.account_closes_wait`. In C the
block is the `PF_NATIVE_SPEC_EXT_RISK` native_c_api.h:868 tail.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy.risk.allow_entry_in()` | `allowed_open_directions` native_run_spec.hpp:809 | `allowed_open_directions` pineforge.h:543 | `native_risk_limits_strategy.cpp` | Refuses at the fill, with `OpeningDirection` native_order_link.cpp:524. An opening that is sized at its call (`SizeTime::AtAcceptance`) is refused at the call, with `PlacementAdmission`. The Pine adapter checks the setting only at an entry's call and leaves this limit at `Both`. |
| `strategy.risk.max_position_size()` | `max_abs_units` native_run_spec.hpp:805 | `max_abs_units` pineforge.h:544 | `tests/test_native_run_spec.cpp` | Tests the *resulting* book. On TradingView an entry gets at most what the limit leaves, its own waiting units counted, and above the limit an entry call sells the excess. The Pine adapter keeps that rule for a script (ADR-0001, `max_abs_units`: a script ends at 3 where the kernel's cap ends at 2). |
| `strategy.risk.max_drawdown()` | `NativeRiskLimits::max_drawdown` native_run_spec.hpp:443 | `risk_max_drawdown` native_c_api.h:2459 | `native_risk_limits_strategy.cpp` | `NativeLossLimit` native_run_spec.hpp:387 is account currency, or a percent of the running peak when `percent` native_run_spec.hpp:389 is set. Blocks openings to the end of the run. |
| `strategy.risk.max_intraday_loss()` | `NativeRiskLimits::max_intraday_loss` native_run_spec.hpp:444 | `risk_max_intraday_loss` native_c_api.h:2462 | `native_risk_limits_strategy.cpp` | Percent is of the day's opening equity. Blocks to the end of its own day. |
| `strategy.risk.max_cons_loss_days()` | `NativeRiskLimits::max_consecutive_loss_days` native_run_spec.hpp:445 | `risk_max_consecutive_loss_days` native_c_api.h:2464 | `native_risk_limits_strategy.cpp` | Counts *days* that close with a realized loss; the adapter's streak counts days that close with less equity than the day before, open lots included, as `loss_days_count_open` in `order_rules` does it for every run. `NativeRiskDay` native_run_spec.hpp:398 chooses the session day or the civil date in the spec timezone. |
| `strategy.risk.max_intraday_filled_orders()` | `NativeRiskLimits::max_fills_per_day` native_run_spec.hpp:446 | `risk_max_fills_per_day` native_c_api.h:2466 | `native_trail_risk_strategy.cpp` | Applied fills counted as they settle; reaching the limit blocks the next opening, not the fill that reached it. Read the ledger back with `native_risk_state` native_host.hpp:1283. |

The whole block is **for native programs only**: no script's run declares it.
A script's limits go by rules of their own (rule 22 in `docs/order-machine.md`).
Its waiting orders stay in place and can still trade, the drawdown is asked at
fills that end units, and the daily loss at each new price while a position is
open. The daily limits and the losing days go by one and the same day.
That day starts with the run's first bar and with each one
on which `session.isfirstbar` is true: the first bar of a day, also an early one, and
the first after a comma in the symbol's `session` field. A window after `U`
continues that day. On a date that the hours leave out, such as a Saturday that trades, the flag can be false all day; there each session begins by the clock. Continuous or unset sessions roll at midnight in the exchange time zone.
So a day also starts at the reopen after a holiday that shares its daily bar with the
next day (recorded on TradingView), and twice where the chart's grid cuts a day's first
bar short, because the flag is true on two bars there (derived, not recorded).
See ADR-0001's `risk` row and the design record's §3.6.1 for the reasons;
`tests/test_adapter_risk_relower.cpp` compares the two paths.

## Margin and liquidation {#pine_to_native_map_margin}

Use `NativeMarginModel` to set each side's opening and maintenance fractions.
A zero opening fraction leaves that side free to open without margin. It
must then name a maintenance fraction, and with one of 0 it has no margin at
all, like the side of a script with `margin_long = 0`. Omitting maintenance means
the machine never liquidates that side for margin. For one opening fraction
on both sides, set `initial_margin_fraction` alone. It sets no maintenance
requirement.

| Purpose | C++ | C |
|---|---|---|
| Opening limit | `initial_long`, `initial_short` | `margin_initial_long`, `margin_initial_short` |
| Maintenance | `maintenance_long`, `maintenance_short` | Set the corresponding `margin_has_maintenance_long` or `margin_has_maintenance_short` flag and supply `margin_maintenance_long` or `margin_maintenance_short` |
| Size of a call, as a multiple of the shortage | `margin_call_multiple` | `margin_call_multiple` (set to 1 for the default) |
| Whether a call also covers its own fee and slippage. A script's call doesn't, a native run's does by default | `margin_call_covers_cost` | `margin_call_covers_cost` under `PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST` |
| Whether a call waits for its turn as a script's does, and with it the close of a risk limit. By default a native run's trades at the look that finds it | `order_rules.account_closes_wait` | `PF_NATIVE_ORDER_RULE_ACCOUNT_CLOSES_WAIT` in `order_rules` |
| Your own names for a call, as exit id and exit comment | `liquidation_label`, `liquidation_comment` | `margin_liquidation_label`, `margin_liquidation_comment` |
| Notice after the fill | `on_native_margin_call(const native_order::MarginCallEvent&)` | `on_margin_call(void*, const pf_native_event_v1*)`, and `strategy_native_margin_call_v1` for the whole call |

The order machine checks equity, decides how many units to liquidate and
names the order, from `Margin call 0` on, unless you set a name. The notice gives
the booked price of the sale (`mark`), the `side` and the `units` it cut, the
position before and after it, and what it leaves behind at that price: the
`equity`, the margin `required` for the rest and its `liquidation_price`. Its
`id` is the numbered name, also where you set one of your own; in C `number` is
that number. The C callback returns 0 to go on. A C host reads the order's name as the closed trade's
exit id (`strategy_closed_trade_exit_id`).

## Calculation context {#pine_to_native_map_context}

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| script body at bar close | `on_native_bar` native_host.hpp:837 | `on_bar` native_c_api.h:2658 | `hello_kernel.cpp` / `hello_kernel_c.c` | The one pure virtual. Called once per closed script bar — and, with the default cadence, at every calculation there is: the kernel routes all of them through `on_native_recalculate` native_host.hpp:855, whose default forwards here. |
| every calculation, tagged with its reason | `on_native_recalculate` native_host.hpp:855 with `NativeCalculationReason` native_host.hpp:740 | `on_recalculate` native_c_api.h:2695 | `native_calc_on_fills_strategy.cpp` | **Installing it REPLACES `on_native_bar` for every calculation** — in C++ you override the forwarding away, and in C a non-NULL `on_recalculate` is what the kernel calls instead of `on_bar`. A host that wants both calls the other itself from here; a C host that installs only `on_recalculate` and still expects `on_bar` silently trades nothing. |
| `barstate.isconfirmed` | `NativeCalculationReason::BarClose` native_host.hpp:741 | `on_recalculate` native_c_api.h:2695 | `native_calc_on_fills_strategy.cpp` | The script bar's own calculation is delivered for every run, whatever the cadence is. |
| `barstate.isrealtime` | `NativeStateView::phase` native_host.hpp:257 with `NativeRunPhase` native_host.hpp:41 | `pf_native_state_v1` native_c_api.h:1918 | `native_market_strategy.cpp` | `Batch`, `Warmup`, `Realtime`. |
| bar-open pre-pass | `on_native_bar_open` native_host.hpp:833 | `on_bar_open` native_c_api.h:2657 | `native_calc_on_fills_strategy.cpp` | Receives the whole script bar by default; `NativeOpenBarView::OpenOnly` native_run_spec.hpp:159 masks that lookahead (H = L = C = open, volume 0) for a host that must decide at the open with open-only information. |
| the bar so far, mid-bar | `current_partial_bar` native_host.hpp:983 | `strategy_native_partial_bar_v1` native_c_api.h:3272 | `native_calc_on_fills_strategy.cpp` | Never runs ahead of the cursor: at a fill inside a leg it holds the points already reached and never the later high. |
| a fill | `on_native_applied` native_host.hpp:885 | `on_applied` native_c_api.h:2670 | `native_calc_on_fills_strategy.cpp` | The hook comes once per fill, before the next order is taken, also on the way between two halts. |
| raw input before aggregation | `on_native_input` native_host.hpp:818 | `on_input` native_c_api.h:2655 | `native_auxiliary_feed_strategy.cpp` | Every accepted confirmed input bar, before aggregation or matching. The hook receives the complete bar: see the lookahead warning in @ref native_engine. |
| a lower-timeframe sub-bar | `on_native_sub_bar` native_host.hpp:870 | `on_sub_bar` native_c_api.h:2705 | `tests/test_native_calc_timing.cpp` | `NativeCalculationReason::SubBar` is reserved and never delivered to the recalculate hook — a sub-bar has its own callback. |
| `time`, `bar_index`, the bar's calendar interval, session facts | `NativeDecisionContext` market_driver.hpp:123 with `NativeCoordinate` market_driver.hpp:72 | `pf_native_decision_v1` native_c_api.h:1603 | `hello_kernel.cpp` | `NativeCoordinate::interval_index` is the sequential SCRIPT-bar index on every run, including aggregation; `input_interval_index` names the input slot for a host that needs input cadence. Both are copied onto the callback stack, and mutating them changes nothing. In C++ `script_interval` market_driver.hpp:127 and `input_interval` market_driver.hpp:126 add the calendar facts (eligible open, last traded close, next period and next input opens); the C decision carries the script interval's five instants and the session days of its open and of the next input in its tail, presented to a callback table at `PF_NATIVE_CALLBACKS_V1_POLICY_SIZE` or later, and no input interval. The C `on_input` callback receives the input index separately. The session-day facts are the three rows below. |
| `session.ismarket` | `in_session` market_driver.hpp:164 | `in_session` native_c_api.h:1621 | a private test | The script bar is in session on the run's own calendar (`NativeRunSpec::session` / `timezone`), read at its label, or at its interval's first eligible instant when that is later (a bar opening inside a break); a D/W/M bar holds whole session days, so it is always true there. The calendar applies a session's day mask to the session day's trading date: Sunday 17:00 CT of an overnight `1700-1600:23456` session is Monday's session, in session. A script's `session.ismarket` reads a bar in the same way, in a request the requested bar. In C, read the three session bytes only when `session_facts` native_c_api.h:1620 is 1. |
| `session.isfirstbar` | `opens_session_day` market_driver.hpp:165 | `opens_session_day` native_c_api.h:1622 | a private test | In session, and the bar before it is not, or is on another session day. The session day rolls at the session's first window start, so an overnight session is one day across local midnight (Tokyo `2230-0500`: its days open at 22:30), and the night before a weekend ends one. In Pine a night and a day part joined by `U` go on over the weekend as one session. "The bar before" is the one the run holds — the batch input, the stream warmup — else the calendar's previous eligible input slot across declared breaks; a run's first bar opens its day. On a chart with extended hours Pine's `session.isfirstbar` spans the pre- and post-market bars (the Pine host widens it), and this fact is Pine's `session.isfirstbar_regular`. |
| `session.islastbar` | `closes_session_day` market_driver.hpp:166, `closes_session_day_open_ended` market_driver.hpp:167 | `closes_session_day` native_c_api.h:1623 | a private test | In session, and the bar after it is not, or is on another session day, "the bar after" read the same way. A batch's final bar closes its day (a batch is complete input); `closes_session_day_open_ended` reads the calendar there instead, for a host recomputing a batch whose last input is still forming (C++ only: a C host's live edge is a stream). A stream's bars read the calendar, so a stream cannot see an early close its session string does not declare: a half day's 12:45 closes the day in a batch (the next bar held is the next day's) but not in a stream (ADR-0001, ruling "Session-day facts at a bar with nothing held after it"). On an intraday chart Pine's own `session.islastbar` / `session.islastbar_regular` go by the timetable instead of these facts: the rule stands with `strategy_set_realtime_tail` on @ref live_surface. |
| the price at the current point | `current_execution_point` native_host.hpp:997 | `price` native_c_api.h:1615 | `native_selected_strategy.cpp` | The readiness preview `inspect_current_execution` native_host.hpp:1010 is an observation, never an apply token; `execute_current` native_host.hpp:1019 is the apply. |

## Position, account and report {#pine_to_native_map_report}

Three surfaces answer this namespace, and which one you use is the whole
migration decision:

1. **Live, inside a callback** — `physical_position` native_host.hpp:1246,
   `native_marked_equity` native_host.hpp:1258, `native_open_lots`
   native_host.hpp:1251, `native_liquidation_price` native_host.hpp:1274.
2. **The protected accessors your host inherits.** The statistics Pine exposes
   as `strategy.*` are ordinary protected member functions of
   `NativeStrategyHost`, and so of your own class: `net_profit`
   engine.hpp:1794, `gross_profit` engine.hpp:1795, `gross_loss`
   engine.hpp:1798, `current_equity` native_host.hpp:1604 and the rest. They are
   reachable from inside your host exactly as they are from inside a generated
   Pine strategy, and `native_open_lots_strategy.cpp` reads every one of them.
3. **The report, after the run** — `fill_report` native_host.hpp:2323 into a
   `pf_report_t` pineforge.h:428, which is what a C host reads.

One rule governs the whole table, in two scopes. The equity **series** is
recorded only under `KernelRecorded` (or `KernelRecordedAtHostMarks`); the
default `HostRecorded` leaves that series, and every `pf_equity_stats_t`
figure walked out of it, to the host. The equity **extremes** and the
**position-size peaks** are a property of the run and are there under every
policy. The extremes are folded once per script calculation, at the bar's
close, or at the host's own marks under `KernelRecordedAtHostMarks`. The peaks
count the position held after each fill, including positions opened and reduced
between two calculations; under `KernelRecordedAtHostMarks` they count the
position held at the host's marks and nothing between them, unless
`report_every_look` is set. So a host on the
default reads both truthfully without recording a curve.
`native_open_lots_strategy.cpp` runs the same bars under both policies and
prints the difference. A mark books no cash and places no order, so the two
runs close the same trades for the same money.

A Pine account is measured at every price of a bar, and it pays an entry's fee
when the order fills. A port that wants its report measured there too sets
`report_every_look` native_run_spec.hpp:837 and `report_entry_fee_when_paid`
native_run_spec.hpp:845. Both are off by default, and neither moves a trade.
The figures can still differ from the Pine original's: on a bar with a fill a
converted script's curve holds the equity at that fill, a port's the equity at
the close, and a converted script's run-up and drawdown follow a rule of their
own ([Trading metrics reference](@ref metrics)).

For event readback, C++ `NativeRunSpec::event_retention` defaults to `Window`:
the kernel retires events at script-bar boundaries, so a host that inspects
`native_events(0)` only after a run must request `Full`. A host that consumes
events during the run can keep `Window` and acknowledge its cursor with
`native_acknowledge_events` native_host.hpp:1317. A C caller that omits the
extension's retention word keeps `Full` for ABI compatibility.

Pine's `strategy.openprofit` is the **gross** mark-to-market move of open
positions. TradingView charges an entry's commission when the entry fills, so
`strategy.netprofit` is the closed trades' net profit less the entry fees the
open lots have paid, and `strategy.equity` (initial capital plus both) is net
of those fees (the private fixture set `open_entry_fee_charged`). A script counts
them among its losses, as one running sum: an entry adds its fee, and each trade
takes its own share out again. Net profit is then what the trades have won, less
the sum of what they have lost and what the open lots have paid. A native open lot's
`unrealized_pnl` and `native_marked_equity(mark)` deduct its remaining entry
commission too, so the marked equity is Pine's equity. The last digits can differ
where the program's account takes each fee off its own lot, as it does unless
`ten_digit_money` is `true`. To recover
the gross open profit, add the open lots' `entry_commission` once, at the same
mark. The Pine host has the sum of these fees ready after every fill, so a script
that reads its equity or its gross loss on every bar reads no open lot for it.
At a close of exactly 0 a script reads nothing of what is open:
`strategy.openprofit` is 0, and `strategy.equity` has only the entry fees off that
the open lots have paid. The native values and the report keep the full gain or
loss there.

The report's trade statistics (`pf_trade_stats_t` in the all, long and short
blocks) count **report-only range-end rows** when
`report_open_position_at_end` is enabled. Protected `BacktestEngine` closed
trade accessors count booked closes only. To compare any of the C trade
statistics below with Pine's closed-trade statistics, aggregate C
`pf_trade_t` rows with `open_at_end == 0`; the direct values and the
`gross_loss` sign conversion apply to the report as printed only when
range-end reporting is off.

`strategy.avg_trade_percent`, `strategy.avg_winning_trade_percent` and
`strategy.avg_losing_trade_percent` read running totals over closed trades,
so reading them takes constant time as the trade list grows. They use the
same row order with or without a report sink. Report-only marks for
positions still open at the end of the run do not enter these averages.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy.account_currency` | No separate native account code | No separate native account code | `hello_kernel.cpp` / `native_fx_roll_strategy.cpp` | The instrument's quote code is `currency` native_run_spec.hpp:783 (`currency` pineforge.h:539). Pine uses the declared account code, or the quote code for `currency.NONE` or an omitted currency. A native host supplies the conversion directly: `account_fx` native_run_spec.hpp:794 is the positive scalar and `configure_native_fx_curve` native_host.hpp:1130 stages a timestamped curve. The example shows how a rate change moves the maintenance level. |
| `strategy.initial_capital` | `initial_capital` native_run_spec.hpp:792 | `initial_capital` pineforge.h:541 | `hello_kernel.cpp` | The value you declared, unchanged by the run. |
| `strategy.equity` | `native_marked_equity(mark)` native_host.hpp:1258; on the Pine host `current_equity() + open_profit(mark)` pine_strategy_host.hpp:983-1023 | `strategy_native_marked_equity_v1` native_c_api.h:3312 | `native_open_lots_strategy.cpp` | Pine marks at the current `close`. The native marked call takes the mark explicitly and returns balance plus open lots' **net** `unrealized_pnl` native_host.hpp:314, which is Pine's equity: TradingView charges the open lots' paid entry fees. |
| `strategy.netprofit` | on the Pine host `net_profit` pine_strategy_host.hpp:982; `net_profit` engine.hpp:1794 is the closed trades' figure | `pf_report_t::net_profit` pineforge.h:368, less open lots' `entry_commission` | `native_open_lots_strategy.cpp` | The closed trades' net profit less the entry fees the open lots have paid. The report's figure is the closed trades' one, unless `report_entry_fee_when_paid` is on. A converted script's report has those fees taken off already. |
| `strategy.netprofit_percent` | derive: `net_profit` pine_strategy_host.hpp:982 over `initial_capital` native_run_spec.hpp:792 | `pf_trade_stats_t::net_profit_pct` pineforge.h:216 | `native_sized_report_strategy.cpp` | Net profit as a percentage of initial capital. |
| `strategy.grossprofit` | `gross_profit` engine.hpp:1795 | `pf_trade_stats_t::gross_profit` pineforge.h:218 | `native_open_lots_strategy.cpp` | |
| `strategy.grossprofit_percent` | `grossprofit_percent` native_host.hpp:1619 | `pf_trade_stats_t::gross_profit_pct` pineforge.h:219 | `native_sized_report_strategy.cpp` | Of initial capital. |
| `strategy.grossloss` | `gross_loss` engine.hpp:1798 | `pf_trade_stats_t::gross_loss` pineforge.h:221 | `native_open_lots_strategy.cpp` | For booked closed trades the protected C++ accessor is signed (negative for losses), while the C report stores a positive loss magnitude. With range-end reporting off, `-C.gross_loss == gross_loss()` and `netprofit == grossprofit - C.gross_loss`. With it on, C trade statistics include the report-only range-end rows; filter `open_at_end == 0` before comparing to Pine's closed-trade statistics. In a converted script both figures are positive and include the entry fees paid on open lots. |
| `strategy.grossloss_percent` | `grossloss_percent` native_host.hpp:1622 | `pf_trade_stats_t::gross_loss_pct` pineforge.h:222 | `native_sized_report_strategy.cpp` | The same signs as `gross_loss`. |
| `strategy.openprofit` | `open_profit` native_host.hpp:1640 | `strategy_native_marked_equity_v1` native_c_api.h:3312 less realized balance, plus open lots' `entry_commission` | `native_open_lots_strategy.cpp` | Pine's open profit is gross of remaining entry fees. The native marked equity and open-lot `unrealized_pnl` are net of them; use the same explicit mark for every term. |
| `strategy.openprofit_percent` | derive from `open_profit` native_host.hpp:1640 | — | `native_open_lots_strategy.cpp` | Pine's denominator is the initial capital plus `strategy.netprofit`, the open lots' paid entry fees charged. |
| `strategy.max_drawdown` | `max_drawdown_` engine.hpp:2015 | `max_equity_drawdown` pineforge.h:259 | `native_open_lots_strategy.cpp` | Folded under **every** report policy, see the rule above. The scalar is the run's own; the `pf_equity_stats_t` figure derived from the recorded curve still needs `KernelRecorded`. A converted script measures at every account look, and an open gain never raises its peak. |
| `strategy.max_drawdown_percent` | `max_drawdown_percent` pine_strategy_host.hpp:3604 | `max_equity_drawdown_pct` pineforge.h:261 | `native_sized_report_strategy.cpp` | Same rule. C++ divides the largest drop by the initial capital, C by the peak it fell from. A converted script keeps the largest percentage drop so far in both, measuring each drop against its peak; a nonpositive peak contributes 0% at that look. |
| `strategy.max_runup` | `max_runup_` engine.hpp:2016 | `max_equity_runup` pineforge.h:263 | `native_open_lots_strategy.cpp` | Same rule. A converted script measures at every account look, and an open loss never lowers its low. |
| `strategy.max_runup_percent` | `max_runup_percent` pine_strategy_host.hpp:3603 | `max_equity_runup_pct` pineforge.h:265 | `native_sized_report_strategy.cpp` | Same rule. C++ divides the largest rise by the initial capital, C by the low it rose from. A converted script keeps the largest percentage rise so far in both, measuring each rise against its ending high; below zero it counts each lower low a trade books as well, as a part of the low before it. If the percentage is not finite, the previous maximum stands (`best_runup_percent` metrics_fold.hpp:255-258). |
| `strategy.avg_trade` | `avg_trade` engine.hpp:1799-1802 | `pf_trade_stats_t::avg_trade` pineforge.h:225 | `native_open_lots_strategy.cpp` | C divides report net profit by the number of trades it counts, the C++ average uses closed trades alone. In a converted script the two can differ by the effect of entry fees on open lots. |
| `strategy.avg_trade_percent` | `avg_trade_percent` engine.hpp:1804 | `pf_trade_stats_t::avg_trade_pct` pineforge.h:226 | `native_sized_report_strategy.cpp` | |
| `strategy.avg_winning_trade` | `avg_winning_trade` engine.hpp:1811 | `pf_trade_stats_t::avg_win` pineforge.h:228 | `native_sized_report_strategy.cpp` | |
| `strategy.avg_winning_trade_percent` | `avg_winning_trade_percent` engine.hpp:1817 | `pf_trade_stats_t::avg_win_pct` pineforge.h:229 | `native_sized_report_strategy.cpp` | |
| `strategy.avg_losing_trade` | `avg_losing_trade` engine.hpp:1814 | `pf_trade_stats_t::avg_loss` pineforge.h:231 | `native_sized_report_strategy.cpp` | The same signs as `gross_loss`. In a converted script the two can differ by the effect of entry fees on open lots. |
| `strategy.avg_losing_trade_percent` | `avg_losing_trade_percent` engine.hpp:1826-1834 | `pf_trade_stats_t::avg_loss_pct` pineforge.h:233 | `native_sized_report_strategy.cpp` | C++ keeps the sign of the mean return on losing trades. The C report negates that mean. |
| `strategy.wintrades` | `count_wintrades` engine.hpp:1835 | `pf_trade_stats_t::num_wins` pineforge.h:208 | `native_open_lots_strategy.cpp` | |
| `strategy.losstrades` | `count_losstrades` engine.hpp:1836 | `pf_trade_stats_t::num_losses` pineforge.h:209 | `native_open_lots_strategy.cpp` | |
| `strategy.eventrades` | `eventrades` engine.hpp:1679 | `pf_trade_stats_t::num_even` pineforge.h:210 | `native_open_lots_strategy.cpp` | Public, not protected: a zero-profit closed row. Win + loss + even is the closed-row count, which the example asserts. |
| `strategy.max_contracts_held_all` | `max_contracts_held_all` engine.hpp:1143 | — | `native_open_lots_strategy.cpp` | `pf_trade_stats_t` has no max-contracts-held field. A C host must derive the peak from position/open-lot observations; there is no direct C report counterpart. |
| `strategy.max_contracts_held_long` | `max_contracts_held_long` engine.hpp:1144 | — | `tests/test_native_report_truth.cpp` | No direct C report counterpart; derive the long-side peak from position/open-lot observations. |
| `strategy.max_contracts_held_short` | `max_contracts_held_short` engine.hpp:1145 | — | `tests/test_native_report_truth.cpp` | No direct C report counterpart; derive the short-side peak from position/open-lot observations. |
| `strategy.position_size` | `NativePhysicalPosition::signed_units` native_host.hpp:269 | `strategy_native_position_v1` native_c_api.h:3057 | `hello_kernel.cpp` | Signed: no separate direction field. |
| `strategy.position_avg_price` | `NativePhysicalPosition::average_price` native_host.hpp:270 | `strategy_native_position_v1` native_c_api.h:3057 | `native_selected_strategy.cpp` | Volume-weighted over the open lots. |
| `strategy.position_entry_name` | `native_open_lots` native_host.hpp:1251 then the last row's `entry_label` native_host.hpp:306 | `strategy_native_open_lot_get_v1` native_c_api.h:3098 | `native_open_lots_strategy.cpp` | Pine reports the newest entry's id; the native book lets you read any lot's. |
| `strategy.margin_liquidation_price` | `native_liquidation_price` native_host.hpp:1274 | `strategy_native_liquidation_price_v1` native_c_api.h:3320 | `native_margin_strategy.cpp` | Solved from the declared maintenance requirement, so it answers `nullopt` when the model declares none or the slope is degenerate (a long at full maintenance has no finite level). |
| `strategy.convert_to_account()` | `account_fx` native_run_spec.hpp:794 or `configure_native_fx_curve` native_host.hpp:1130 | `strategy_configure_native_fx_curve_v1` pineforge.h:593 | `native_fx_roll_strategy.cpp` / `tests/test_native_fx_curve.cpp` | Supply a scalar or a timestamped curve. For different currencies the Pine host multiplies by the supplied rate at the bar's open (`strategy_convert_to_account` src/source/pine_strategy_host.cpp:8201-8209). A chart bar has one conversion rate, the one in force at its open. |
| `strategy.convert_to_symbol()` | Same rate, in the other direction | `strategy_configure_native_fx_curve_v1` pineforge.h:593 | `tests/test_native_fx_curve.cpp` | The Pine host divides by the rate (`strategy_convert_to_symbol` src/source/pine_strategy_host.cpp:8211-8219). Both conversions return the original amount when the currencies match. |

@anchor pine_to_native_map_trades
## Open trades {#pine_to_native_map_open_trades}

`native_open_lots(mark)` native_host.hpp:1251 answers one `NativeOpenLot`
native_host.hpp:301 per open physical lot, in book order (oldest first,
`NativePhysicalPosition::lot_count` native_host.hpp:271 rows). The C twin is
`strategy_native_open_lot_count_v1` native_c_api.h:3090 then
`strategy_native_open_lot_get_v1` native_c_api.h:3098 into a
`pf_native_open_lot_v1` native_c_api.h:1894, whose two strings borrow the
snapshot until the next count call. `mark` is the price the three marked fields
are computed at; Pine's builtins mark at the current `close`. Reading it moves
no fill, no hash and no row. `native_open_lots_strategy.cpp` is the runnable
version of this whole table.

Each row also carries the identity Pine has no word for: `entry_incarnation`
native_host.hpp:303 is the never-reused request record whose fill opened the
lot, and `cycle` native_host.hpp:304 the position cycle a later `BindOpening`
native_order.hpp:435 names.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy.opentrades` | `native_open_lots` native_host.hpp:1251 | `strategy_native_open_lot_count_v1` native_c_api.h:3090 | `native_open_lots_strategy.cpp` | The row count, which equals `lot_count` native_host.hpp:271. |
| `strategy.opentrades.entry_id()` | `entry_label` native_host.hpp:306 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | The opening request's `label` native_order.hpp:546. |
| `strategy.opentrades.entry_comment()` | `entry_comment` native_host.hpp:307 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | The opening request's `comment` native_order.hpp:547. |
| `strategy.opentrades.entry_bar_index()` | `entry_bar_index` native_host.hpp:309 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | Script-bar index of the opening fill. |
| `strategy.opentrades.entry_time()` | `entry_time_ms` native_host.hpp:308 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | Effective time of the opening fill, Unix ms. |
| `strategy.opentrades.entry_price()` | `entry_price` native_host.hpp:310 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | The booked price: slippage and the price grid are already applied. |
| `strategy.opentrades.size()` | `signed_units` native_host.hpp:311 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | Pine and native open-lot sizes are signed: positive long, negative short; `side` native_host.hpp:305 also records direction. Raw `Trade.qty` / `pf_trade_t::qty` use a magnitude plus `is_long`. |
| `strategy.opentrades.commission()` | `entry_commission` native_host.hpp:312 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | The entry fee still on the lot, account currency. A partial close takes its share onto the closed row: the example's FIFO reduce leaves 1.5 units carrying 1.5 of a 2.00 ticket. |
| `strategy.opentrades.profit()` | `unrealized_pnl` native_host.hpp:314 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | The move from `entry_price` to `mark` in account currency, **net of `entry_commission`** — the lot's own term of the marked equity. Gross is `unrealized_pnl + entry_commission`. Pine's word also takes off the fee of closing the lot at the mark. |
| `strategy.opentrades.profit_percent()` | derive: `unrealized_pnl` native_host.hpp:314 over entry cost | — | `native_open_lots_strategy.cpp` | Entry cost is `entry_price * abs(signed_units) * point_value * account_fx`. Pine's word divides its own profit, both fees taken off, by that cost plus `entry_commission`. |
| `strategy.opentrades.max_runup()` | `favorable_excursion` native_host.hpp:315 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | Largest move for the lot over every print and fill it was open for, account currency, gross of fees, with `mark` folded in. Prints count as they are, fills with their slippage. Pine's own number is this less the entry share, floored at zero. |
| `strategy.opentrades.max_runup_percent()` | derive from `favorable_excursion` native_host.hpp:315 | — | `native_open_lots_strategy.cpp` | The snapshot carries the facts, not the ratio. |
| `strategy.opentrades.max_drawdown()` | `adverse_excursion` native_host.hpp:316 | `pf_native_open_lot_v1` native_c_api.h:1894 | `native_open_lots_strategy.cpp` | Largest move against the lot, likewise; both excursions are magnitudes `>= 0`. Pine's own number is this plus the entry share. |
| `strategy.opentrades.max_drawdown_percent()` | derive from `adverse_excursion` native_host.hpp:316 | — | `native_open_lots_strategy.cpp` | |
| `strategy.opentrades.capital_held` | `open_trades_capital_held` native_host.hpp:1625-1628 | — | `native_open_lots_strategy.cpp` | `pf_trade_stats_t` carries no capital-held field. The C++ accessor returns zero when flat. Otherwise it multiplies the absolute value of position size times average entry price by the point value. |

A NaN `mark` keeps every booking fact, leaves `unrealized_pnl`
native_host.hpp:314 NaN and folds nothing into the excursions — the example
asserts this at every calculation. A host that owns lot excursions
(`owns_lot_excursions` native_host.hpp:939) keeps its own sampler, so for that
run the two excursion fields fold `mark` alone.

In Pine, the profit of an open trade in percent starts from the difference
between its value at the mark and at the entry, and takes off the fee of
closing before that of the entry. The largest run-up in percent is the return
of the symbol's smallest quantity, or of one unit where none is declared, at
the best price, less that quantity's share of the entry fee. The largest
drawdown in percent is the same at the worst price with its sign turned. These
two hold for closed trades as well.

## Closed trades {#pine_to_native_map_closed_trades}

`closed_trade_count` engine.hpp:1656 and `closed_trade` engine.hpp:1657 answer
the `Trade` engine.hpp:340 rows this run booked, in booking order;
`report_trade_count` engine.hpp:1669 and `get_report_trade` native_host.hpp:2305
span the same rows followed by the range-end rows
`report_open_position_at_end` native_run_spec.hpp:827 adds. In C the report's
`pf_report_t::trades` pineforge.h:364 carries the numeric fields, and the
strings and the cause come from `strategy_closed_trade_entry_id`
pineforge.h:1615, `strategy_closed_trade_exit_id` pineforge.h:1626,
`strategy_closed_trade_exit_comment` pineforge.h:1629 and
`strategy_closed_trade_close_cause` pineforge.h:1696, which index exactly the
rows of that array.

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `strategy.closedtrades` | `closed_trade_count` engine.hpp:1656 | `total_trades` pineforge.h:358 | `native_open_lots_strategy.cpp` | `closed_trade_count` counts booked closed rows. The C report's `total_trades` also includes range-end rows when `report_open_position_at_end` is enabled; filter `pf_trade_t::open_at_end == 0` to match Pine `strategy.closedtrades`. The JSON report's `summary.total_trades` and `metrics.all.num_trades` count closed trades only, also while a lot is open. |
| `strategy.closedtrades.first_index` | none — the kernel keeps every row | — | `native_open_lots_strategy.cpp` | The kernel keeps every closed trade, as TradingView does in a run over a chosen range, so the first index is always 0, and the converter writes that number. On the chart itself TradingView keeps the newest 9,000 trades and counts from there. |
| `strategy.closedtrades.entry_id()` | `entry_id` engine.hpp:351 | `strategy_closed_trade_entry_id` pineforge.h:1615 | `native_open_lots_strategy.cpp` | The same string the lot carried as `entry_label` native_host.hpp:306. |
| `strategy.closedtrades.entry_comment()` | `entry_comment` engine.hpp:352 | `strategy_closed_trade_entry_comment` pineforge.h:1618 | `native_open_lots_strategy.cpp` | Use the same report row index as for the entry ID. |
| `strategy.closedtrades.entry_bar_index()` | `entry_bar_index` engine.hpp:349 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | Copied from the lot. |
| `strategy.closedtrades.entry_time()` | `entry_time` engine.hpp:341 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | Unix ms. |
| `strategy.closedtrades.entry_price()` | `entry_price` engine.hpp:343 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | |
| `strategy.closedtrades.exit_id()` | `exit_id` | `strategy_closed_trade_exit_id` | `native_margin_strategy.cpp` | For a liquidation, your `liquidation_label`. Without one, the machine supplies the same numbered id as the margin notice. |
| `strategy.closedtrades.exit_comment()` | `exit_comment` engine.hpp:353 | `strategy_closed_trade_exit_comment` pineforge.h:1629 | `native_margin_strategy.cpp` | |
| `strategy.closedtrades.exit_bar_index()` | `exit_bar_index` engine.hpp:350 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | |
| `strategy.closedtrades.exit_time()` | `exit_time` engine.hpp:342 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | |
| `strategy.closedtrades.exit_price()` | `exit_price` engine.hpp:344 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | |
| `strategy.closedtrades.size()` | `qty` engine.hpp:345 with `is_long` engine.hpp:348 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | Pine's accessor is signed: positive long, negative short. Raw `Trade.qty` / `pf_trade_t::qty` are magnitudes with separate `is_long`; apply that direction to match Pine. A partial close books only the closed slice. Of a trade of more than 9,000,000,000,000,000 smallest quantities the last binary digit can differ from Pine's. |
| `strategy.closedtrades.profit()` | `pnl` engine.hpp:346 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | Net of `commission` engine.hpp:362. `pnl + commission` is the gross move, which equals the lot's `unrealized_pnl + entry_commission` at a mark equal to the exit price, scaled to the closed slice. |
| `strategy.closedtrades.profit_percent()` | `pnl_pct` engine.hpp:347 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | Net return on entry cost plus entry fee. |
| `strategy.closedtrades.commission()` | `commission` engine.hpp:362 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | Entry share plus exit share. One cash-per-execution ticket is split by units over every slice of that execution. |
| `strategy.closedtrades.max_runup()` | `max_runup` engine.hpp:360 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | TradingView's net-open-profit basis: the lot's gross favorable excursion less the entry share, floored at zero. The open-lot field is the gross value it is derived from. Pine's is worked out for the symbol's smallest quantity, or for one unit where none is declared, with that quantity's share of the fee, and taken as often as the trade holds it. |
| `strategy.closedtrades.max_runup_percent()` | derive from `max_runup` engine.hpp:360 | — | `native_open_lots_strategy.cpp` | Over `entry_price * qty * point_value * fx` plus the entry fee. |
| `strategy.closedtrades.max_drawdown()` | `max_drawdown` engine.hpp:361 | `pf_trade_t` pineforge.h:200 | `native_open_lots_strategy.cpp` | The adverse excursion plus the entry share, in Pine worked out like the run-up. |
| `strategy.closedtrades.max_drawdown_percent()` | derive from `max_drawdown` engine.hpp:361 | — | `native_open_lots_strategy.cpp` | |

Pine has no word for *why* a row closed. The native row does:
`closed_trade_close_cause` native_host.hpp:2321 (C:
`strategy_closed_trade_close_cause` pineforge.h:1696) distinguishes a script
close, a liquidation, a risk flatten and the range end — the kernel states the
last three itself. The bracket-leg cause (`2`) is the kernel's too for a close
its owner's fill armed — a `WaitForApplied` owner relation with an intent that
only closes, which is what `native_toolkit::submit_bracket` builds — so a
native host's take-profit, stop or trail leg reads `2`; an unowned resting
close, or one bound to an opening already live, reads `1`. The Pine adapter
classifies its own rows by order family instead. Which leg closed a row is its
`exit_id`, the leg's own `label`.

Where money is counted in ten digits, as in Pine, the profit of a closed trade
in percent starts from the difference between its two values and takes off the
fee of the exit before that of the entry.

## Series, indicators, higher timeframes {#pine_to_native_map_series}

| Pine | C++ | C | Runs in | Notes |
| --- | --- | --- | --- | --- |
| `request.security()` | `NativeTimeframeSubscription` native_run_spec.hpp:632 in `subscriptions` native_run_spec.hpp:867, or `declare_timeframe_subscriptions` native_host.hpp:1060 inside `on_native_run_begin` native_host.hpp:815 | `strategy_native_declare_subscriptions_v1` native_c_api.h:3193 | `native_htf_strategy.cpp` | A subscription is a series instance: several may share one timeframe. Completed buckets arrive at `on_native_timeframe_bar` native_host.hpp:829 and the latest is pulled with `native_series_bar` native_host.hpp:1043. `authoritative_bars` native_run_spec.hpp:634 replace a completed bucket's OHLCV. The row's two delivery words are typed in C: `pf_native_lookahead_e` native_c_api.h:963 and `pf_native_gaps_e` native_c_api.h:974. The Pine adapter runs a script's plain requests through these same subscriptions (ADR-0001, `subscriptions`). Another symbol's bars are an instrument feed: `NativeInstrumentFeed` native_run_spec.hpp:721 in `instrument_feeds` native_run_spec.hpp:877, read by a series whose source is `InstrumentFeed` native_run_spec.hpp:629 (C++ only: @ref native_engine, "Instrument feeds: another symbol's bars"). |
| `request.security_lower_tf()` | `NativeAuxiliaryFeed` native_run_spec.hpp:665 with `NativeSeriesSource::AuxiliaryFeed` native_run_spec.hpp:628 | `strategy_native_append_auxiliary_bars_v1` native_c_api.h:3473 | `native_auxiliary_feed_strategy.cpp` | Not the same shape: Pine returns an intrabar *array* per bar, the kernel gives you a finer *series* routed by time. A host that wants the raw sub-bars puts them in `IntrabarPath` native_run_spec.hpp:516 and reads `on_native_sub_bar` native_host.hpp:870 instead. |
| `barmerge.gaps_off` | `NativeTimeframeSubscription::gaps` native_run_spec.hpp:636 set false | `pf_native_subscription_v1::gaps` = `PF_NATIVE_GAPS_HOLD` native_c_api.h:975 | `native_htf_strategy.cpp` | The delivered bucket stands until the next delivery replaces it. |
| `barmerge.gaps_on` | `NativeTimeframeSubscription::gaps` native_run_spec.hpp:636 set true | `pf_native_subscription_v1::gaps` = `PF_NATIVE_GAPS_CLEAR` native_c_api.h:977 | `native_htf_strategy.cpp` | The series is cleared on every input bar it delivers nothing on, so the pull answers empty — the native spelling of `na`. |
| `barmerge.lookahead_off` | `NativeTimeframeSubscription::lookahead` native_run_spec.hpp:635 set false | `pf_native_subscription_v1::lookahead` = `PF_NATIVE_LOOKAHEAD_AT_COMPLETION` native_c_api.h:964 | `native_htf_strategy.cpp` | The default: a bucket is delivered on the input that completes it, before that bar is walked. Read it in `on_native_bar`; for an earlier hook see the lookahead warning in @ref native_engine. |
| `barmerge.lookahead_on` | `NativeTimeframeSubscription::lookahead` native_run_spec.hpp:635 set true | `pf_native_subscription_v1::lookahead` = `PF_NATIVE_LOOKAHEAD_AT_FIRST_INPUT` native_c_api.h:966 | `tests/test_native_htf_subscriptions.cpp` | Delivers a bucket's final values on the input that held its first bar. It is lookahead: use it to reproduce a chart, never to trade. |
| `request.currency_rate()` | none — no FX data feed | `strategy_configure_native_fx_curve_v1` pineforge.h:593 | `native_fx_roll_strategy.cpp` / `tests/test_native_fx_curve.cpp` | The kernel converts with the curve you stage; it fetches nothing. For a Pine script the host hands in the rates of each pair (`strategy_set_currency_rate_series`). |
| `request.dividends()` | none — no fundamentals feed | — | — | A Pine script reads the recorded answers that the run hands in by request key (`strategy_set_recorded_series` pineforge.h:2077). Without them a value that only reaches plots and alerts is `na`, and the run stops where any other is read. A native host fetches and models it itself. |
| `request.earnings()` | none — no fundamentals feed | — | — | Same. |
| `request.financial()` | none — no fundamentals feed | — | — | Same. |
| `request.splits()` | none — no corporate-actions feed | — | — | Same. |
| `request.economic()` | none — no macro data feed | — | — | A Pine script has no way to hand the data in: a value that only reaches plots and alerts is `na`, and the run stops where any other is read. A native host fetches and models it itself. |
| `request.footprint()` | none — no footprint data | — | — | The same for a Pine script, but the `delta()` of a footprint that is the whole expression of another symbol's `request.security` reads a column of that symbol's bars. A native host models it itself. |
| `request.quandl()` | none — deprecated upstream | — | — | As `request.economic()`. |
| `request.seed()` | none — TradingView infrastructure | — | — | Same. |

Indicators and history need no translation at all: `pineforge::ta` ta.hpp:194 is
the same numerics the adapter uses, and beside the standard library the header pulls
only `na`, `series`, `detail/memseries_b` and `window_sum` ta.hpp:2-5, so it is engine-free. `pineforge::Series<T>`
series.hpp:1442-1463 is Pine's history operator as a fixed-capacity ring you push what
you want to keep into. Pine's `input.*` becomes ordinary constructor
parameters: `set_input` native_host.hpp:2364 exists but its getters are protected,
and a native host takes its parameters in C++.

An indicator has two clocks. What it accumulates itself, a sum or the last
values it was given, moves when it is called; the history of its source moves
with the bars, and a bar that skipped the call shows the value given last.
The close one bar back, which the true range in `ATR`, `TR`, `DMI`, `KC` and
`Supertrend` reads, is that bar's own even if it skipped the call. A host that
sets its own bars gives it to `ta::BarContextScope` as the third argument.
`Linreg` and `RCI` alone read a ring of `length + 1` places instead, one for
each bar in turn, because on TradingView a bar that skips `ta.linreg` or
`ta.rci` shows there what an older round left, and 0 before the first, which no
other function does (recorded on TradingView).

### Checked EMA-family source adapters {#pine_to_native_checked_ema_family}

`pineforge::source::PineEma` (include/pineforge/source/pine_ta_length.hpp:147),
`PineTsi` (include/pineforge/source/pine_ta_length.hpp:168), `PineMacd`
(include/pineforge/source/pine_ta_length.hpp:194), `PineKc`
(include/pineforge/source/pine_ta_length.hpp:222) and `PineKcw`
(include/pineforge/source/pine_ta_length.hpp:249) take the arguments of
`ta::EMA`, `ta::TSI`, `ta::MACD`, `ta::KC` and `ta::KCW` and expose the same
`compute` and `recompute` with the same results. The constructor only stores
the lengths and never stops a run. The first `compute` or `recompute` checks
every length through `simple_ta_length`
(include/pineforge/source/pine_ta_length.hpp:65-67) in the signature's order, so
an `na`, zero or negative length stops that call with `pine_invalid_argument`
and TradingView's text; a failed check builds nothing and the next call checks
again. A passed check builds the `ta::` class, and every call then delegates to
it, so a valid length gives that class's values. The adapters do not touch
`ta::ema_na_warmup_flag()`. The code generator uses them for
`ta.ema`, `ta.tsi`, `ta.macd`, `ta.kc` and `ta.kcw`.

### Series-length SMA source adapter {#pine_to_native_series_sma}

`pineforge::source::SeriesSma` (include/pineforge/source/pine_ta_length.hpp:773)
provides an SMA with a length supplied on every evaluation in the Pine source
adapter. The paired code generator uses it for series-length `ta.sma`. Both
length forms carry the same running sum and correction. A series length
held constant gives the fixed-length result on every bar, including `na`
source bars. Keep one instance per written call site and evaluation context.
Its public signatures are below.

```cpp
SeriesSma();
explicit SeriesSma(WindowCacheCapacity cache);
double compute(double source, double current_length);
double recompute(double source, double current_length);
void observe_owned_storage(OwnedStorage& out) const noexcept;
```

Both numeric arguments and the result are `double`. The default constructor
captures the current window cache policy; the explicit constructor takes
`pineforge::WindowCacheCapacity`. Both capture the current TA lookback policy.
Transport numeric Pine operands through the existing `ta_number` overloads
(include/pineforge/source/pine_ta_length.hpp:71-77)
for `double`, `int` and `std::int64_t`, so integer `na` sentinels reach the
adapter as a double NaN.

`compute` (src/source/pine_ta_length.cpp:467-468) makes one logical update per call,
starting at the site's first execution. A non-`na` source appends one retained
observation; an `na` source contributes no sample. Each call uses its current
length to select the last N non-`na` observations and returns `na` while fewer
than N exist. An `na` update still evaluates the current N rather than returning
a cached result for an earlier length. Shrinking and later growing N preserves
access to all observations by default. A positive lookback cap L retains the
most recent L + 1 non-`na` samples regardless of the current length. Length
changes keep the same instance and ring; equal source values on successive
calls remain distinct observations.

`checked_length` (src/source/pine_ta_length.cpp:390-392) validates before either
entry point records or replaces an update. Finite fractional lengths truncate
toward zero. A nonpositive truncated length throws the family's
`length_not_positive` error for `sma`; `na` and other nonfinite lengths throw
its `length_na` error. These carry `pine_invalid_argument`. With a positive
cap L, a length of L + 1 fits; a longer window raises `pine_runtime_limit`
with `limit: max_bars_back` and `max: L`. The Docker runner takes L from
`--limit-ta-lookback`; without it, or with `0`, there is no cap.
Invalid calls leave the logical checkpoint unchanged.
For a valid length, warm-up returns `na` until N non-`na` samples are retained.

`recompute` (src/source/pine_ta_length.cpp:471-472) replaces the most recent logical
update from its pre-update ring head/count, including the oldest value evicted
by a full-ring push. Replacing a value with `na` restores that evicted value;
replacing `na` with a value inserts one observation, evicting the oldest if
full. Repeated recomputations use the same checkpoint and this call's N.
The checkpoint includes the pre-bar sum, correction and active count.
On an unused instance it creates the first logical update. Copy construction
and assignment preserve the ring, head/count, saved eviction and replacement
state, with storage detached before mutation.

The order in `update` (src/source/pine_ta_length.cpp:406) was
recorded on TradingView in November 2026.
Across 400 bars the source repeated `1e16, 1, 1e-16, -1e16, -1`; the
length held at 5, alternated between 5 and 3, or held at 7 in successive
24-bar blocks. Start with two zero doubles, S and C. Before adding a source,
adjust the previous window to N − 1 observations, or as many as exist.
Subtract excess observations oldest first; when growing, add the missing
older observations farthest first. Then add the new source. On an `na`
source, adjust to N and add nothing. Each addition updates S and adds its
two-sum rounding error to C. Return (S + C) / N without folding C back
into S. In particular, adding `1e-16` to a correction of 1 can lose it.

An infinite input takes no slot. If removing or adding a finite input
overflows the running total, `ta.sma` and `math.sum` return `na` on that
bar and every later bar of that call, even after the offending values
leave or the length falls to one. This holds for both length forms.
Replacing the current bar still starts from its pre-bar checkpoint.

The earlier recording through bar 16 in `tv_clock_na_prefix`
(tests/test_series_sma.cpp:239) shows how a missing source affects membership.
The recordings do not cover runtime overrides, whole-history parity across
platforms or rollback in Pine evaluation contexts. Fractional
transport, infinity, overflow and signed zero were not established by these
recordings. Sparse-call routing, repeated calls of the same site within a
bar, same-bar re-execution after multiple calls and requested-context
clocks require separate qualification. These ordinary C++ API rules do not
establish Pine overload admission or TradingView parity for those contexts. Constant-length calls
continue to use `ta::SMA`. The unit test checks both paths bit for bit through
cancellation and missing sources. Its separate 1441-row feed comparison
at N=20 reports difference counts and maximum ULP distance against fixed
`ta::SMA`. If values differ, it prints the first differing row and the row
with the largest ULP distance, with timestamps and hexadecimal values. The
comparison calls the two C++ implementations directly and requires zero differences.

`ensure_capacity` (src/source/pine_ta_length.cpp:395) grows the ring as
non-`na` samples arrive, up to L + 1 when capped. Rollback needs only a
scalar checkpoint. The cache policy controls residency. On ordinary finite
inputs the arithmetic cost is constant for a constant length. A length change
costs one addition per source removed or brought back, up to the retained
history size in one bar. Growing the backing storage copies the retained
history. `observe_owned_storage`
(include/pineforge/source/pine_ta_length.hpp:782-783) reports owned history through
the existing storage accounting. Allocation, capacity and scratch I/O failures
propagate. Ring/checkpoint fields are published after required writes
succeed, including restoration of an evicted oldest value.

## One strategy, three ways {#pine_to_native_three_ways}

The same trivial strategy — buy one unit on the first bar, flatten on the
third — in the three front doors this repository offers. The C++ and the C
versions are files in the tree, and both are CTest rows.

**Pine**, through codegen and the adapter:

```pine
//@version=6
strategy("Hello", overlay = true, initial_capital = 10000,
         default_qty_type = strategy.fixed, default_qty_value = 1)

if bar_index == 0
    strategy.entry("long", strategy.long, qty = 1)
if bar_index == 2
    strategy.close_all()
```

**C++**, against the kernel — `examples/native/hello_kernel.cpp:14` is this
class, and `examples/native/hello_kernel.cpp:34` the spec it runs:

```cpp
#include <pineforge/native_host.hpp>

class HelloKernel : public pineforge::NativeStrategyHost {
    int bars_ = 0;

    void on_native_run_begin() override { bars_ = 0; }

    void on_native_bar(const pineforge::Bar&,
                       const pineforge::NativeDecisionContext&) override {
        ++bars_;
        if (bars_ == 1) {
            submit_market({pineforge::order_action::Transact{1.0}, "hello-long", ""});
        } else if (bars_ == 3) {
            submit_market({pineforge::execution::Flatten{}, "hello-flat", ""});
        }
    }
};
```

The host is a class; the run is one `NativeRunSpec` native_run_spec.hpp:766
naming the clock, instrument, account and fees; `configure_native`
native_host.hpp:1120 applies it and `run` native_host.hpp:2176 drives the bars.

**C**, against the same kernel — `examples/native/hello_kernel_c.c:32` is this
callback and `examples/native/hello_kernel_c.c:62` the run spec:

```c
#include <pineforge/pineforge.h>

static int on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* decision) {
    struct state* st = (struct state*)user;
    pf_native_request_v1 request;
    ++st->bars;
    if (st->bars == 1) { /* fill request with PF_NATIVE_INTENT_TRANSACT, +1 unit */ }
    else if (st->bars == 3) { /* fill request with PF_NATIVE_INTENT_FLATTEN */ }
    return 0;   /* non-zero fails the run with PF_NATIVE_FAILURE_CALLBACK */
}
```

The host is a `pf_native_callbacks_v1` native_c_api.h:2650 table handed to
`strategy_native_host_create_v1` native_c_api.h:2858; the run is
`pf_native_run_spec_v1` pineforge.h:535 plus `pf_native_run_spec_ext_v1`
native_c_api.h:2421 through `strategy_configure_native_ext_v1`
native_c_api.h:3411, and `strategy_native_run_v1` native_c_api.h:2890 drives
the bars into a `pf_report_t` pineforge.h:428.

Three rules govern the C door:

1. **Every struct is tagged and size-prefixed.** Set `struct_size`
   native_c_api.h:2226 and `version` native_c_api.h:2227; a mismatch is refused
   with a documented negative status and mutates nothing.
2. **A callback must not unwind, and must return 0.** A non-zero return latches
   `NativeFailureCode::CallbackException` native_host.hpp:69 and ends the run
   `Failed`, readable with `strategy_native_state_v1` native_c_api.h:3174.
3. **Installing `on_recalculate` replaces `on_bar`.** A C host that installs
   only the recalculate hook and still expects the bar hook silently trades
   nothing.

Not every C++ capability has a C spelling. These include
`prepare_native_begin` (a C host supplies each begin argument itself),
`native_aggregates_input_bars` (a C host names both timeframes in its own spec),
`inspect_current_execution` native_host.hpp:1010 (not in C yet:
`strategy_native_execute_current_v1` applies the command and is no preview), the
two market-only conveniences `submit_market` / `replace_market`, and
`native_closed_rows_amended` (a C host cannot write the rows it would name).
Every other C++ capability the 1.0 C surface lacks (record fields, hook answers,
conveniences, library functions) is a row of the 1.0 C boundary table in
@ref native_engine, with its reason and the checker row that pins it. A C host
can supply an anchored level with `on_anchored_level`, set price and opening
shape with `on_execution_terms`, size a host-sized close with `on_close_units`,
judge a fill with `on_precommit`, query size with
`strategy_native_sized_units_v1`, and extend the state hash with
`on_hash_extension`. The `COVERAGE` comment block in `native_c_api.h`
lists every public member with either its C spelling or that reason, and
`scripts/check_native_c_api_surface.py` proves the list is exactly that class's
public surface.

## A worked migration, end to end {#pine_to_native_worked}

The strategy below uses six things a Pine author would expect to be hard to
port: it sizes by **cash**, brackets on a **price grid**,
trails in **ticks**, runs a **margin model with maintenance**, carries a **risk
limit**, and decides on a **higher-timeframe series**. Everything it needs is
on this page.

```pine
//@version=6
strategy("Six", overlay = true, initial_capital = 10000,
         default_qty_type = strategy.cash, default_qty_value = 2500,
         commission_type = strategy.commission.percent, commission_value = 0.1,
         margin_long = 20, margin_short = 20, pyramiding = 1)

htfClose = request.security(syminfo.tickerid, "60", close)

if close > htfClose and strategy.position_size == 0
    strategy.entry("long", strategy.long)
    strategy.exit("bracket", "long", profit = 40, loss = 20, trail_points = 30, trail_offset = 8)
```

### 1. The declaration becomes one spec

```cpp
pineforge::NativeRunSpec spec;
spec.identity = {"six", 1};
spec.input_tf = "15";  spec.script_tf = "15";
spec.ticker = "MOCK";  spec.tickerid = "TEST:MOCK";  spec.type = "crypto";
spec.currency = "USDT";  spec.basecurrency = "ETH";
spec.timezone = "UTC";   spec.session = "24x7";
spec.initial_capital = 10000.0;
spec.point_value = 1.0;  spec.account_fx = 1.0;
spec.price_tick = 0.25;                                     // the instrument's ladder
spec.fee_kind = pineforge::NativeFeeKind::Percent;
spec.fee_value = 0.1;                                       // commission_value = 0.1 -> 0.1 %
spec.max_open_lots = 1;                                     // pyramiding = 1
```

Nothing is inferred. `price_tick` native_run_spec.hpp:795 is the ladder the
next three blocks all measure against, and `fee_value`
native_run_spec.hpp:800 is a **percent**, spelled exactly as Pine's
`commission_value` is: `0.1` charges 0.1 % of each execution's notional. A
fraction there (`0.001`) would charge a hundred times too little.

### 2. The price grid, the margin model and the risk limit

```cpp
spec.price_grid = pineforge::NativePriceGrid::QuantizeFillsAndTriggers;
spec.grid_rounding = pineforge::NativeGridRounding::HalfUp;

pineforge::NativeMarginModel margin;
margin.initial_long = 0.20;                 // margin_long = 20 % -> a fraction
margin.initial_short = 0.20;                // margin_short = 20 %; the side is never used
margin.maintenance_long = 0.15;             // what Pine cannot say
spec.margin = margin;

pineforge::NativeRiskLimits risk;
risk.max_drawdown = pineforge::NativeLossLimit{20.0, true};   // 20 % of the peak
risk.action = pineforge::NativeRiskAction::FlattenAndBlock;
spec.risk = risk;
```

A side may waive the opening requirement, the liquidation or both.
`initial_* == 0.0` is the **maintenance-only** spelling — the host owns opening
admission on that side — and it is legal only where that side's `maintenance_*`
is set. A `maintenance_*` of 0 beside it is `margin_long = 0` or `margin_short = 0`:
that side has no margin. This strategy never shorts, so its short side simply keeps the ordinary
requirement `margin_short = 20` declares, `initial_short = 0.20`. Writing
`initial_short = 0.0` there with no `maintenance_short` would state nothing at
all, and `configure_native` would refuse the whole spec with
`MarginSideUndeclared` native_run_spec.hpp:1117.
The grid is what puts a level and a fill on the tick. `native_price_grid_strategy.cpp`
runs one strategy under four grid configurations; `native_margin_strategy.cpp`
matches the margin notice to the closed trade.

### 3. The higher-timeframe series

```cpp
void on_native_run_begin() override {
    pineforge::NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    declare_timeframe_subscriptions({hourly});
}
```

`native_series_bar(0)` native_host.hpp:1043 then answers the latest completed
hourly bucket inside any callback — `request.security(…, "60", close)` is
`native_series_bar(0)->close`. `native_htf_strategy.cpp` is the runnable
version, including what `gaps` native_run_spec.hpp:636 changes.

A compiled strategy's series lie on the grid of its chart. A port that has to
give the same buckets sets `NativeRunSpec::series_on_chart_grid` (*Bars on the
grid of a chart* in @ref native_engine). Once a compiled strategy's run lists
trading days, a day whose bars stop early waits for the next session; a port that
lists them too sets `series_wait_for_close`. Where the bars end inside the last bar of
the chart, a compiled strategy does not calculate that unfinished bar
([The last chart bar](@ref lifecycle_historical_calendar_tail)). Neither does a native
run, unless it sets `calculate_unfinished_period`.

### 4. The entry: cash, with commission paid separately

```cpp
pineforge::native_order::Sized sized;
sized.side  = pineforge::native_order::Side::Long;
sized.basis = pineforge::native_order::CashValue{2500.0};
sized.time  = pineforge::native_order::SizeTime::AtAcceptance;
sized.price = pineforge::native_order::SizePrice::SignalOnTick;
const auto entry = submit({sized, "long", ""});
// SubmitResult::handle is an optional: empty on a rejection, which the
// reject reason beside it names.
```

`SizeTime::AtAcceptance` sizes the order at the call, as Pine does; the default
sizes it at the match. Without `reserve_percent_fee` the entry spends the full
2500 and pays its commission on top. Set it, and a percent fee is kept back:
the money, also that of an `EquityFraction`, is divided by one plus the fee.

### 5. The bracket, anchored and trailing in ticks

```cpp
namespace no = pineforge::native_order;
const no::WaitForApplied owner{*entry.handle, no::NativeArmVisibility::PendingUntilArmed,
                               no::NativeArmFirstMatch::AfterArmPrint,
                               no::NativeArmScope::Book};

no::Request take_profit{no::Reduce{no::OwnerOpenedUnits{}}, "tp", ""};
take_profit.trigger = no::Limit{0.0};
take_profit.anchor  = no::FromOwnerFill{+40.0, true, no::NativeAnchorRounding::Directional};
take_profit.owner   = owner;
take_profit.group   = no::Member{/*group=*/1, /*cohort=*/1, no::GroupEffect::Cancel};

no::Request stop_loss = take_profit;
stop_loss.label   = "sl";
stop_loss.trigger = no::Stop{0.0};
stop_loss.anchor  = no::FromOwnerFill{-20.0, true, no::NativeAnchorRounding::Directional};
stop_loss.group   = no::Member{1, 2, no::GroupEffect::Cancel};

no::Request trail{no::Reduce{no::OwnerOpenedUnits{}}, "trail", ""};
// An anchored trail's ARM threshold comes from the owner's fill, so arm_price
// is left absent: that is the anchored spelling. The 0.0 placeholder means the
// same; any other level is refused (InvalidTrigger), as on an anchored limit.
trail.trigger = no::Trail{0.0, std::nullopt, no::TrailTicks{8.0}};
trail.anchor  = no::FromOwnerFill{+30.0, true, no::NativeAnchorRounding::Directional};
trail.owner   = owner;
trail.group   = no::Member{1, 3, no::GroupEffect::Cancel};

submit(take_profit);  submit(stop_loss);  submit(trail);
```

Members of one cohort leave each other alone, so each exit has its own.

Three legs placed before the entry has a price. The trigger levels are left
unwritten on purpose — `0.0` for the limit and the stop, an absent `arm_price`
for the trail: `FromOwnerFill` native_order.hpp:328 stores
`fill ± ticks * price_tick` at the arm, and `Directional` puts it on the
tick. Pine's `trail_points = 30` is the *arm* distance (the
anchor) and `trail_offset = 8` the *ride* distance (`TrailTicks`
native_order.hpp:270) — two different numbers that Pine spells in one call.
`native_bracket_strategy.cpp` and `native_trail_risk_strategy.cpp` are the
runnable halves.

### 6. The decision

```cpp
void on_native_bar(const pineforge::Bar& bar,
                   const pineforge::NativeDecisionContext&) override {
    const auto hourly = native_series_bar(0);
    if (!hourly || physical_position().signed_units != 0.0) return;
    if (bar.close > hourly->close) { /* the entry and the three legs above */ }
}
```

### Run it

The six blocks are the port, not a sketch of it. The CTest row
`test_pine_to_native_worked` copies them out of this page by script
(`tests/extract_pine_to_native_worked.py`), compiles them against
`PineForge::kernel` with only a class skeleton, a `main` and a set of bars around
them (`tests/test_pine_to_native_worked.cpp`), and runs them on sixteen
15-minute bars whose first hourly close is 100. `configure_native` answers
`Applied` and no request is refused. The first close above the hourly close,
101, buys `2500 / 101` cut to 24.75247524 units at the next open,
101; the take-profit leg closes them at 111, forty ticks up, with `exit_id`
`tp`, and its two siblings are withdrawn with it — the history records them
as `CancelReason::Group`, because one group holds all three; the row's
commission is 0.1 % of both notionals, about 5.2475. The row computes every one of those numbers
from the Pine block at the top of this section, so a block that stops
configuring, or stops charging what the Pine declares, fails it. Two further
sets drive the same extracted host: one arms the trail at
`101 + 30 × 0.25 = 108.5` and closes at its best minus eight ticks; the other
closes the stop at `101 - 20 × 0.25 = 96`.

### What a Pine author gets wrong the first time

1. **Nothing is implicit.** Pine gets the symbol, session, timezone, tick size
   and capital from the chart and the `strategy()` call. The spec names all of
   them, and `configure_native` native_host.hpp:1120 refuses an incomplete value
   rather than filling a default.
2. **Submission is not execution.** A request submitted on bar *k* is
   *accepted* on bar *k* and *filled* at the next eligible point — the open of
   bar *k+1* under the default `NativeCloseExecution::NextEligiblePoint`
   native_run_spec.hpp:41. Acceptance and fill are separate rows in
   `native_events` native_host.hpp:1291.
3. **`strategy.entry` reverses, `Transact` does not.** While the other side is
   held, spell the entry `ReverseTo` native_order.hpp:108: it closes that side
   and opens the size it names, in one fill. With nothing held there is nothing
   to turn, and it ends with `NoOppositeExposure`; send a `Transact` then.
   `physical_position().signed_units` says which of the two it is at the call.
   The turn trades later, at the next opening, and there the older order goes
   first. When that opening lies behind the old stop or target of the position,
   the old order trades, nothing is held any more, and the `ReverseTo` ends
   with `NoOppositeExposure`. The events of that bar say so, no call does. So
   turn such a position in five calls: take back the old stop and the old
   target with `cancel`, `submit` the `ReverseTo`, and hang the new stop and
   the new target on it (see [Brackets](@ref pine_to_native_brackets)).
4. **Most percents become fractions — two stay out of 100.** `margin_long = 20`
   is `0.20` and `EquityFraction{0.10}` native_order.hpp:143 is ten percent.
   The two exceptions keep Pine's own unit: `fee_value` native_run_spec.hpp:800
   under `NativeFeeKind::Percent`, so `commission_value = 0.1` is
   `fee_value = 0.1`, and a `NativeLossLimit` whose `percent`
   native_run_spec.hpp:389 is set, so `20.0` is twenty percent.
5. **The equity curve is opt-in.** `trade_count` engine.hpp:1647 and
   `get_trade` engine.hpp:1648 read booked trades without requiring a curve.
   The engine tracks equity extremes and position-size peaks during execution.
   For a curve, choose `KernelRecorded` native_run_spec.hpp:75 for one point
   per calculation or `KernelRecordedAtHostMarks` native_run_spec.hpp:76
   to choose when the host marks each point. See
   [Position, account and report](@ref pine_to_native_map_report).

## Building and exporting {#pine_to_native_building}

Standalone executable — link the library and run:

```bash
cmake -S . -B build -DPINEFORGE_BUILD_EXAMPLES=ON
cmake --build build -j 4 --target example_hello_kernel
./build/examples/native/hello_kernel
```

Every host on this page, each with its test. This builds the whole test suite as well:

```bash
cmake --build build -j 4
ctest --test-dir build -R example_
```

`PINEFORGE_BUILD_EXAMPLES` CMakeLists.txt:37 builds every host under
`examples/native/`, and each gets a CTest row that fails on a nonzero exit, a
signal or a missing summary line — the row's assertion is the
`_pf_example_line_hello_kernel` beside it (examples/native/CMakeLists.txt:101).

A kernel-only build drops the Pine layer entirely:

```bash
cmake -S . -B build-kernel -DPINEFORGE_BUILD_SOURCE_LAYER=OFF -DPINEFORGE_BUILD_EXAMPLES=ON
```

`PINEFORGE_BUILD_SOURCE_LAYER` CMakeLists.txt:43 OFF leaves `libpineforge.a`
holding exactly the objects of `PineForge::kernel` CMakeLists.txt:201, and
every example already links that target, so a source-layer symbol reaching an
example is a link error in the default build too.

Loadable module — the form `pineforge-live` and the C ABI harnesses `dlopen`.
Codegen emits the `extern "C"` entry points for a Pine strategy; for a native
host, one macro does it:

```cpp
#include <pineforge/native_module.hpp>

class MyHost : public pineforge::NativeStrategyHost { /* … */ };

PINEFORGE_EXPORT_NATIVE_STRATEGY(MyHost);
```

`PINEFORGE_EXPORT_NATIVE_STRATEGY` native_module.hpp:511 defines
`strategy_create` pineforge.h:625, `strategy_free` pineforge.h:631,
`strategy_set_input` pineforge.h:694, `strategy_set_override` pineforge.h:705,
`strategy_set_magnifier_volume_weighted` pineforge.h:713, `run_backtest`
pineforge.h:641, `run_backtest_full` pineforge.h:658, `report_free`
pineforge.h:672 and `strategy_metrics_only_capability_v1` native_module.hpp:513.
The engine supplies `strategy_configure_native_v1` pineforge.h:556,
`strategy_execution_contract` pineforge.h:457, `strategy_initial_capital`
pineforge.h:1714 and the stream functions starting with `strategy_stream_begin`
c_abi.cpp:908. The factory calls `pf_abi_version` native_module.hpp:402
so a static link keeps the runtime object.

The host class must derive from `NativeStrategyHost` and must not be `final`:
the macro wraps it in one derived class, `Module` native_module.hpp:181, which
is what makes the engine's protected presentation-error string (returned by
`strategy_get_last_error`) writable from the C boundary.

Two example modules are built twice — as executables by
`PINEFORGE_BUILD_EXAMPLES` CMakeLists.txt:37, and as the runner's MODULE
targets `native_market_example` runner/CMakeLists.txt:361 and `native_selected_example` runner/CMakeLists.txt:367 — from the same sources.

## Verifying parity {#pine_to_native_parity}

A native host is *not* a TradingView-parity claim. When you port a strategy
that already exists in Pine and want to know exactly where the two differ, run
the twin harness of the design record's §3.1 (b) (`docs/design/native-feature-parity.md`):

1. **Same inputs.** One probe, one bar feed, one `NativeRunSpec`. Run it
   through codegen + the adapter, and through your `NativeStrategyHost`.
2. **Diff trades by identity, never by trade number.** Compare entry time,
   exit time, entry price, exit price, quantity, pnl and commission. A trade
   number shifts the moment one row is added or dropped, which turns a
   one-trade difference into a whole-list difference.
3. **Then diff the detail.** Event order and kind from `native_events`
   native_host.hpp:1291, ownership (which opening a close consumed), and the
   continuation hash `native_continuation_hash` native_host.hpp:1352.
4. **Explain every difference against a named rule.** First switch on in your run what
   a script's run has: `ten_digit_money`, the words of `order_rules` and the settings
   that this page names. What is left belongs to a script's calls; §1 of
   `native-feature-parity.md:42` marks those rows. A difference that maps to one of
   them is expected. A difference that does not is a bug in the port or in the kernel.

For the repository's own gates, a change to the kernel or the adapter must
keep the validation corpus byte-identical: `scripts/check_corpus_parity.sh`
on top of `scripts/ci_preflight.py` and `scripts/ci_verify.py`. A native host
that only *uses* the public API changes nothing there by construction. The
whole contributor workflow — the boundary rule, the guards, the floors and the
parity contract — is in [CONTRIBUTING.md](../../CONTRIBUTING.md), and the
version written for an LLM contributor is
[Contributing as an LLM](@ref contributing_llm).
