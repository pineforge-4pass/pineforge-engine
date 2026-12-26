# PineScript v6 Runtime Coverage

> **What this page is.** A complete map of the Pine v6 surface area that
> `libpineforge.a` actually implements: which features have a dedicated
> runtime class or function, which features are deliberately left to the
> consuming compiler, and which features are not supported anywhere in
> PineForge today.
>
> **Audience.** Anyone using PineForge as a backend — building a custom
> Pine-to-C++ transpiler against this runtime, integrating PineForge into
> a strategy harness, or auditing what is *actually* covered before
> trusting the parity claim. Source-of-truth files: the headers under
> [include/pineforge/](../include/pineforge/) and the implementations
> under [src/](../src/).
>
> **Two layers of "supported".** PineForge as a whole = (a) this runtime
> plus (b) PineForge's separate, source-available PineScript-to-C++ transpiler
> (pineforge-codegen). Some Pine
> surface (arrays, UDTs, most scalar `math.*` calls) has no dedicated
> runtime class because the transpiler emits the implementation inline using
> the C++ standard library or generated structs. Maps span both layers:
> `map.hpp` provides the `PineMap<K,V>` runtime and the transpiler routes its
> supported map surface through that handle type. The transpiler also owns the
> conservative type/admission checks for map-bearing history, collection, and
> specialization boundaries. Where this distinction matters, the buckets below
> call it out explicitly.
>
> **Out of scope today.** Plots, chart rendering and alert delivery are not
> implemented by this runtime regardless of consumer. Drawing objects (`line`,
> `box`, `label`, `linefill`, `chart.point`) are: `drawing.hpp` keeps their
> geometry as data a strategy reads back. The runtime accepts continuous
> ordered-trade streams, but it does not emit alert events.

## Coverage summary


| Category                    | Runtime status                                                             | What `libpineforge.a` owns                                                                                                                                                                                                                                                                                                                                          |
| --------------------------- | -------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Engine / strategy lifecycle | Supported                                                                  | `BacktestEngine`, one-shot `run(...)` overloads, continuous historical-to-realtime streams, bar loop, raw-trade broker passes, `on_bar(...)` hook, and cumulative reporting.                                                                                                                                                                                       |
| Strategy orders             | Supported                                                                  | `strategy_entry / order / exit / close / close_all / cancel / cancel_all` with OHLC-path fill resolution, OCA, pyramiding, slippage, commissions, margin gates, partial / FIFO-vs-ANY closes, trailing stops, and TV deferred-flip carry handling.                                                                                                                  |
| Strategy state / accessors  | Supported                                                                  | Position state, equity / drawdown / runup tracking, win / loss counts, full closed- and open-trade accessor methods, intraday fill counter.                                                                                                                                                                                                                         |
| Strategy risk               | Supported                                                                  | The order machine keeps all six `strategy.risk.*` limits: `allow_entry_in` direction allow-list, `max_position_size`, `max_drawdown` (abs / % of peak equity), `max_intraday_loss` (abs / % of equity), `max_cons_loss_days`, and `max_intraday_filled_orders` (latch-till-day-rollover cap-close).                                      |
| Inputs                      | Value support only                                                         | `unordered_map<string,string>` injection plus typed getters (`get_input_*`). UI metadata is the consumer's problem.                                                                                                                                                                                                                                                 |
| `ta.*`                      | Broad runtime support                                                      | 59 official Pine v6 `ta.*` functions plus 8 official `ta.*` series variables backed by stateful runtime classes, and a free `pivot_point_levels(...)`. Stateful classes expose both `compute(...)` (advance state) and `recompute(...)` (re-run on the same bar without permanently advancing history).                                                             |
| `math.*`                    | Narrow runtime backing                                                     | Runtime owns only the random numbers (`math::RandomStream`) and rolling `math::Sum`; everything else is left to consumer-emitted code.                                                                                                                                                                                                                              |
| `str.*`                     | Narrow runtime backing                                                     | Runtime owns `pine_str_format`, `pine_str_format_time`, `pine_str_match`, `pine_str_split`, `pine_str_tostring`. `pine_str_format_time` reads the pattern letters of Java's `SimpleDateFormat`, with English names and weeks from Sunday.                                                                                                                                                                                                                                                       |
| `request.security()`        | Partial                                                                    | Runtime owns the security state machine, ratio / calendar aggregation, lookahead / gaps semantics, lower-TF arrays, per-security diagnostics, and the merge of another symbol's installed bars. |
| Bar magnifier               | Supported                                                                  | TradingView's own intrabars, built from a feed finer than the chart (`source/magnifier_intrabars.hpp`); with the chart's own bars only, OHLC-path sampling with 6 distribution modes plus optional volume-weighted sample density.                                                                                                                                                                                                                                                                          |
| Time / session / timezone   | Supported                                                                  | `pine_time` / `pine_time_close` with session filtering and a mutex-guarded `tz_util::ScopedTimezone`.                                                                                                                                                                                                                                                               |
| Timeframe parsing           | Supported                                                                  | `tf_to_seconds`, `tf_ratio`, `tf_change`, `detect_timeframe`, calendar boundary detection, `TimeframeAggregator` (passthrough / ratio / calendar).                                                                                                                                                                                                                  |
| Numeric matrices            | Supported                                                                  | `PineMatrix` over `Eigen::MatrixXd` — construction, access, transforms, linear algebra, predicates.                                                                                                                                                                                                                                                                 |
| Typed matrices              | Supported                                                                  | `PineGenericMatrix<T>` (header-only template) for `int / bool / string / color / UDT` element types — structural ops only (numeric methods stay on `PineMatrix`).                                                                                                                                                                                                   |
| Series history              | Supported                                                                  | `Series<T>` ring buffer with Pine `[k]` semantics.                                                                                                                                                                                                                                                                                                                  |
| Color                       | Supported                                                                  | `pine_color` constants plus `new_color`, `r`, `g`, `b`, `t` helpers.                                                                                                                                                                                                                                                                                                |
| `na` / `is_na`              | Supported                                                                  | Generic `na<T>()` and `is_na(...)` for double / integer / bool, plus null-ID detection for `PineMap<K,V>`.                                                                                                                                                                                                                                                           |
| Logging / runtime errors    | Supported                                                                  | `pine_log_info / warning / error`, `pine_runtime_error` (throws).                                                                                                                                                                                                                                                                                                   |
| Maps                        | Supported within explicit codegen boundaries                               | `map.hpp` provides ordered `PineMap<K,V>` handles, Pine alias/copy/null semantics, typed missing values, a pair limit for each map ([50,000 in a converted script, or your own number](pages/memory-management.md#memory_script_ends)), and primitive-only rollback snapshots. Generated strategies use this runtime for the maps of a script. A key is a string, a number, a bool, a color or an enum; a value is of any type that an array holds, a type of the script included. A map whose values are arrays, maps or matrices is refused. A map has a history (`m[1]`); a request that can't run the lines of the script on its own bars refuses that. |
| Arrays / UDTs               | **No runtime module** (Pine surface still supported via consumer compiler) | Pine arrays and UDTs work through transpiler-emitted `std::vector<T>` and generated C++ structs. Recursive snapshotting for UDTs or collections containing map/reference handles remains a codegen/type-system responsibility.                                                                                                                                        |
| Drawing / plotting / alerts | Drawings as data; no plotting or alert module | `drawing.hpp` keeps `line` / `box` / `label` / `linefill` / `chart.point` geometry as data that trading logic reads back; visual setters are accepted no-ops. Plots and alerts: PineForge's transpiler parses-and-skips these so the strategy still compiles and runs, but no visual side-effects are emitted. Tables and polylines aren't drawn either, but a script can ask which of them stand (`na()`, `table.all`, `polyline.all`).                                                                                                                                                                            |


## Public C ABI

`<pineforge/pineforge.h>` is the **single canonical consumer header**. It has
exactly 131 public `PF_API` declarations: 111 of the 127 runtime implementations (the other sixteen are declared in `execution_observer.h`, `selected_window.h`, `report_sink.h`, `memory_plan.h` and `bar_csv.h`) and twenty
per-strategy generated exports. Every compiled PineForge strategy `.so` exports
that public set, except that `strategy_declares_bar_magnifier` is exported only
by a script that declares `use_bar_magnifier = true` and the three [outputs](outputs.md) exports only by a module that records outputs; older modules lack the six
opt-in [checked-settings exports](checked-settings.md) and the two opt-in
[execution-capability exports](strategy-capabilities.md). The historical 28-symbol module sentence was not a current
module inventory; the grouped table below is a guide, not the count:


| Symbol                                   | Role                                                              |
| ---------------------------------------- | ----------------------------------------------------------------- |
| `strategy_create`                        | Allocate a strategy instance                                      |
| `strategy_free`                          | Release the instance                                              |
| `run_backtest`                           | Run with auto-detected timeframe                                  |
| `run_backtest_full`                      | Run with timeframe + magnifier configuration                      |
| `report_free`                            | Free arrays inside a filled `pf_report_t`                         |
| `strategy_closed_trade_entry_incarnation`| Read per-run physical entry provenance                            |
| `strategy_set_input`                     | Override a Pine `input.*()` value                                 |
| `strategy_set_override`                  | Override a `strategy(...)` declaration param                      |
| `strategy_set_magnifier_volume_weighted` | Toggle volume-weighted magnifier                                  |
| `strategy_set_trace_enabled`             | Toggle per-bar trace recording                                    |
| `strategy_set_trade_start_time`          | Earliest Unix-ms at which order commands may fire                 |
| `strategy_stream_begin`                  | Warm on confirmed OHLCV and enter realtime mode                   |
| `strategy_stream_push_tick`              | Push one normalized ordered trade                                |
| `strategy_stream_push_calculation`       | Calculate on the running bar at a given price and time           |
| `strategy_stream_push_ticks`             | Push one contiguous ordered-trade array                           |
| `strategy_stream_advance_time`            | Confirm elapsed bars; only a native host gets quiet ones          |
| `strategy_stream_end`                    | End the realtime lifecycle                                       |
| `strategy_stream_fill_report`            | Snapshot cumulative warmup + realtime state                       |
| `strategy_set_chart_timezone`            | Chart display TZ (intraday-day rollover gates)                    |
| `strategy_set_syminfo_timezone`          | Exchange TZ (`syminfo.timezone`)                                  |
| `strategy_set_syminfo_session`           | Chart trading hours in local time                                |
| `strategy_set_syminfo_string`            | A text of `syminfo` by its name, any other name for the script alone; `session_kind` sets `syminfo.session` (`regular` or `extended`) |
| `strategy_set_syminfo_mintick`           | Instrument tick size (`syminfo.mintick`)                          |
| `strategy_set_syminfo_pointvalue`        | Futures $-per-point multiplier (`syminfo.pointvalue`)             |
| `strategy_set_syminfo_metadata`          | Inject fundamental / exchange metadata by Pine member name        |
| `strategy_set_account_currency_fx_series`| Effective-time quote-to-account conversion curve                  |
| `strategy_set_account_currency_fx_scalar`| Host-supplied scalar quote-to-account rate (an explicit 1.0 counts) |
| `strategy_set_currency_rate_series`      | Rates of one pair of currencies, each from its time on            |
| `strategy_configure_native_fx_curve_v1` | Stage or clear an immutable FX curve on a Ready native handle     |
| `strategy_get_last_error`                | Error message from the most recent failed run                     |
| `pf_version_get`                         | Runtime version (struct)                                          |
| `pf_abi_version`                         | Strategy-module compatibility and caller-allocated POD layout version |
| `pf_version_string`                      | Runtime version (string)                                          |


POD types (`pf_bar_t`, `pf_trade_tick_t`, `pf_trade_t`, `pf_report_t`,
the metrics/equity structs, `pf_security_diag_t`, `pf_trace_entry_t`,
`pf_version_t`) and the `pf_magnifier_distribution_t`
enum complete the surface. **Stability:** from 1.0.0,
[the public contract](pages/public-contract.md) states the rules: within the same
`PINEFORGE_VERSION_MAJOR`, struct layouts and `extern "C"` signatures are
append-only. Before 1.0 they were not (`pf_report_t` grew and two
`pf_equity_stats_t` fields were renamed after v0.13.1; see CHANGELOG.md). New fields may be appended; existing fields are never
reordered, removed, or retyped. New functions may be added; existing
functions are never removed or signature-changed. Compile-time
`static_assert`s in `src/c_abi.cpp` pin the layouts against drift.

The C++ headers generated strategies compile against (`<pineforge/engine.hpp>`,
`<pineforge/ta.hpp>`, the Pine source layer under `include/pineforge/source/`)
are outside the version guarantee; the codegen pairing rule covers them. The
native C++ API (`<pineforge/native_host.hpp>` and the headers
[the public contract](pages/public-contract.md) lists) is a public surface.

## Runtime modules — file layout

Headers live under [include/pineforge/](../include/pineforge/) and
implementations under [src/](../src/). Several large concerns are
split across multiple `.cpp` files (declarations stay in the matching
single `.hpp`):


| Module             | Header                   | Source                                                                                                                                                                                                                                   | Pine-facing role                                                                                                                                              |
| ------------------ | ------------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Public C ABI       | `pineforge.h`            | `c_abi.cpp` (+ layout `static_assert`s) | 131 public `PF_API` declarations: 111 of the 127 runtime implementations plus twenty per-strategy generated exports. `memory_plan.h` adds `strategy_memory_plan_v1`, which names the bytes of a run before it starts, and `pf_heap_files_v1` and `pf_heap_files_own_limit_v1`, which say whether a run whose memory is used up [goes on in files](pages/memory-management.md#memory_heap), and take a limit that the host has set for itself. `bar_csv.h` adds `pf_bar_csv_read_v1`, which reads bars out of CSV text. `strategy_set_aux_security_feed_borrowed_v1` installs a finer feed without copying it. `strategy_set_chart_bars` takes the chart's own bars for a run whose input is finer than the chart. `strategy_set_account_currency_fx_scalar` installs the host-supplied scalar account-currency rate. `strategy_set_currency_rate_series` installs the rates of one pair of currencies. `strategy_configure_native_fx_curve_v1` stages the additive native FX curve. `strategy_set_scratch_tables_v1` selects the scratch-table backend. `strategy_set_scratch_live_order_ids_limit_v1` (`include/pineforge/pineforge.h`) optionally limits active order IDs in bounded scratch; zero sets no separate limit. `strategy_release_run_results_v1` (`include/pineforge/pineforge.h`) releases completed-run scratch after the last result read. `strategy_set_cache_policy_v1` selects optional resident cache allowances. `report_sink.h` adds the T-summary query `strategy_report_sink_summary_v1`, and `pf_report_rows_take_v1`, which turns the lines of a report file into JSON rows. `pf_report_cache_stats` reads run-wide command-cache and ledger diagnostics. `pf_output_series_limit_set_checked` and `pf_output_series_limit_failure` configure and report the creation-time recorded-series limit. `pf_ta_lookback_limit_set_checked` (`include/pineforge/pineforge.h`) sets the maximum bars back for series-length TA before the strategy is created. `pf_array_elements_limit_set_checked`, `pf_matrix_elements_limit_set_checked` and `pf_map_pairs_limit_set_checked` set where [each array, matrix and map ends](pages/memory-management.md#memory_script_ends). |
| Engine             | `engine.hpp`             | `engine_run.cpp`, `engine_stream.cpp`, `engine_execution.cpp`, `engine_orders.cpp`, `engine_path_resolve.cpp`, `engine_trade_accessors.cpp`, `engine_security.cpp`, `engine_report.cpp`, `native_execution_consumer.cpp` | One-shot and continuous lifecycle, native request matching/settlement, orders, reports, inputs / syminfo, magnifier, TF aggregation, and `request.security` plumbing.                  |
| Engine internals   | `engine_internal.hpp`    | (private cross-TU header)                                                                                                                                                                                                                | `pineforge::internal::*` types and helpers shared between engine `.cpp` partitions; not part of the public ABI.                                               |
| Technical analysis | `ta.hpp`                 | `ta_moving_averages.cpp`, `ta_oscillators.cpp`, `ta_volatility_trend.cpp`, `ta_extremes_volume.cpp`, `ta_misc.cpp`                                                                                                                       | Official `ta.*` functions and series variables backed by stateful runtime classes with `compute` / `recompute`, plus `pivot_point_levels(...)` free function. |
| Math               | `math.hpp`               | `math.cpp`                                                                                                                                                                                                                               | Inline `math::RandomStream` generator and rolling `math::Sum` class.                                                                                          |
| Strings            | `str_utils.hpp`          | `str_utils.cpp`, `str_match.cpp`                                                                                                                                                                                                         | Format, format-time, regex match, split, and numeric-to-string helpers.                                                                                       |
| Timeframe          | `timeframe.hpp`          | `timeframe.cpp`                                                                                                                                                                                                                          | TF string parsing, ratio computation, calendar detection, `TimeframeAggregator`.                                                                              |
| Session / time     | `session_time.hpp`       | `session_time.cpp`                                                                                                                                                                                                                       | `pine_time(...)`, `pine_time_close(...)` with session and timezone gating.                                                                                    |
| Timezone           | (private) `timezone.hpp` | `timezone.cpp` | `tz_util::ScopedTimezone` — `TZ` env-var swap guarded by a per-image mutex for formatting and calendar conversion. Internal; not in public include path. |
| Bar magnifier      | `magnifier.hpp`          | `magnifier.cpp`                                                                                                                                                                                                                          | OHLC price-path sampling with six distribution modes; optional volume-weighted sample density.                                                                |
| Matrices           | `matrix.hpp`             | `matrix.cpp`                                                                                                                                                                                                                             | Eigen-backed `PineMatrix`.                                                                                                                                    |
| Generic matrices   | `generic_matrix.hpp`     | header-only                                                                                                                                                                                                                              | Template `PineGenericMatrix<T>` over `std::vector<std::vector<T>>` (T=bool specialized to `vector<vector<char>>`) for non-double element types.               |
| Maps               | `map.hpp`                | template runtime plus creation policy in `script_store.cpp`                                                                                                                                                                                | `PineMap<K,V>` handle runtime with insertion ordering, Pine-aware primitive keys, null IDs, a pair limit for each map, explicit container copy, and primitive-value snapshot/restore. The transpiler emits this runtime for its supported map boundary. |
| Drawings           | `drawing.hpp`            | template; for the four kinds a script draws it stands in `source/pine_drawing.cpp` | `line` / `box` / `label` / `linefill` handles in per-type arenas, and `chart.point`: geometry as data, no rendering. |
| Series history     | `series.hpp`             | template; for plain values its storage stands in `series.cpp`                                                                                                                                                                           | Generic `Series<T>` deque with `push` / `update` / `[k]` indexing.                                                                                            |
| `na`               | `na.hpp`, `map.hpp`      | header-only                                                                                                                                                                                                                              | `na<T>()` generators and `is_na(...)` checks, including the null-ID overload for `PineMap<K,V>`.                                                             |
| Bar struct         | `bar.hpp`                | header-only                                                                                                                                                                                                                              | `struct Bar { double open, high, low, close, volume; int64_t timestamp; };` (Unix milliseconds).                                                              |
| Color              | `color.hpp`              | header-only                                                                                                                                                                                                                              | 17 named ARGB constants plus `new_color`, `r`, `g`, `b`, `t`.                                                                                                 |
| Logging            | `log.hpp`                | `source/pine_log.cpp`                                                                                                                                                                                                                    | `pine_log_info / warning / error` (stderr) and `pine_runtime_error` (throws `std::runtime_error`).                                                            |


## Engine lifecycle

`NativeStrategyHost` is an abstract class, and `BacktestEngine` is another name
for it; the consumer compiler emits a strategy class that derives from
`source::PineStrategyHost` (a `NativeStrategyHost`) and implements
`on_bar(const Bar&)`.
Three `run(...)` overloads are exposed:

```cpp
void run(const Bar* bars, int n);

void run(const Bar* input_bars, int n_input,
         const std::string& input_tf,
         const std::string& script_tf,
         int bar_magnifier = -1,            // 0: off, positive: on, negative: not given
         int magnifier_samples = 4,
         MagnifierDistribution magnifier_dist = MagnifierDistribution::ENDPOINTS);

void run(const Bar* input_bars, int n_input,
         const std::string& input_tf,
         const std::string& script_tf,
         const std::unordered_map<std::string, std::string>& inputs,
         const SymInfo& syminfo,
         const void* overrides = nullptr,   // opaque; a source::StrategyOverrides* here
         int bar_magnifier = -1,
         int magnifier_samples = 4,
         MagnifierDistribution magnifier_dist = MagnifierDistribution::ENDPOINTS);
```

The TF-aware overload auto-detects `input_tf` from bar timestamps when
empty (via `detect_timeframe`) and defaults `script_tf` to `input_tf`.
The full overload additionally injects `SymInfo`, the input map, and a
`StrategyOverrides` struct (NaN / `-1` mean "leave default").

`StrategyOverrides` only carries a fixed set of override fields:
`initial_capital`, `commission_value`, `default_qty_value`, `pyramiding`,
`slippage`, `commission_type`, `default_qty_type`, `process_orders_on_close`,
`calc_on_order_fills`, `close_entries_rule`, `max_unfilled_orders`, `backtest_fill_limits_assumption` (`source/pine_adapter.hpp`). Anything else (currency, margin, risk thresholds,
etc.) must be set by the generated subclass — there is no runtime entry
point for it.

Per-input runtime overrides are written via `set_input(key, value)` /
`clear_inputs()` on `BacktestEngine` before `run(...)`. Magnifier sample
density can be flipped to volume-weighted via
`set_magnifier_volume_weighted(bool)`.

## Strategy orders and state

### Order entry points

These are members of `source::PineStrategyHost`
(`include/pineforge/source/pine_strategy_host.hpp`).


| Method                                                                                                      | Notes                                                                                                                                                                                                                 |
| ----------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `strategy_entry(id, is_long, limit, stop, qty, comment, oca_name, oca_type, qty_type)`                      | Replaces an existing pending order with the same `id`. No entry fills inside its call: under `process_orders_on_close=true` a plain market entry fills at the bar's close, after the calculation.                    |
| `strategy_order(id, is_long, qty, limit, stop, oca_name, oca_type)`                                         | "Raw" pending order. When direction opposes the open position the order is treated as exit-style for fill resolution.                                                                                                 |
| `strategy_order(id, is_long, qty, limit, stop, oca_name, oca_type, comment)`                                | The eight-argument form. The `comment` is the Signal text of the order's fills in the trade list; the seven-argument form is this call with an empty comment.                                                         |
| `strategy_exit(id, from_entry, limit, stop, trail_points, trail_offset, trail_price, qty_percent, comment)` | Reserves a slice of the open position; partial exits with the same `id` are one-shot per live position.                                                                                                               |
| `strategy_close(id, comment, qty, qty_percent, immediately)`                                                | FIFO close by entry id (or all when `id` is empty). Honours `PineStrategyConfig::close_entries_rule_any` for ANY-mode partial close. `immediately` bypasses pending-order resolution.                                                    |
| `strategy_close_all(comment, immediately)`                                                                  | A close for every lot, named `Close position order`. `strategy.close_all` is written as this call; a `strategy_close` with an empty `id` closes the same lots under the id `Close entry(s) order strategy.close_<k>`, with k the call's place in the script.                          |
| `strategy_cancel(id)` / `strategy_cancel_all()`                                                             | Drops pending orders by id or globally.                                                                                                                                                                               |


Native resting requests are resolved at each native driver decision point,
which walks a 4-waypoint OHLC path (`O → H → L → C` or `O → L → H → C`
depending on open proximity to high vs low). The runtime resolves stop
/ limit priority, gap fills, opposing-stop arbitration, OCA siblings,
and trail levels along that path. A market order and a stop pay the script's
slippage (`PineStrategyConfig::slippage`, in ticks), a limit doesn't;
[the fill model](pages/fill-model.md) has the price of every kind of order.
On a tick feed, each print is its own decision point, and a resting limit
fills at the first print that reaches or passes it. If that print opens a bar
or is the first one the limit meets, the order gets the print's better price;
a later print that jumps over the limit fills it at the limit itself, as the
OHLC path of a bar does.

Priced `strategy.entry` orders also track TradingView's deferred-flip
carry rule. When an opposite priced entry is placed while a position is
open, then fires later from flat after a `strategy.close` /
`strategy.close_all`, the runtime opens `qty + carried_position_qty`.
Source order inside a single `on_bar(...)` matters: close calls that
appear before the entry reduce the captured carry for that entry.

`strategy_exit` accepts price params (`profit`, `loss`, `limit`, `stop`,
`trail_*`); the runtime's exit method itself does not enforce that at
least one is set — that policy lives outside the runtime.

### Position-sizing and commission

Quantity sizing is governed by `PineStrategyConfig::default_qty_type`
(enum `QtyType { FIXED, PERCENT_OF_EQUITY, CASH }`) and
`default_qty_value`. A Pine v6 script that omits `initial_capital`,
`default_qty_type` or `default_qty_value` runs with 100000,
`strategy.percent_of_equity` and 100, which the generated constructor declares;
a hand-built `PineStrategyConfig` keeps 1000000, `strategy.fixed` and 1.
Commission is `commission_type_`
(enum `CommissionType { PERCENT, CASH_PER_ORDER, CASH_PER_CONTRACT }`)
and `commission_value_`. Both are per-trade; there is no separate
runtime entry point for `strategy.default_entry_qty`.

Margin uses `PineStrategyConfig::margin_long` / `margin_short` percentages
(`100` = no leverage). The Pine adapter admits an opening by TradingView's
money rule and books TradingView's margin calls through a maintenance-only
`NativeMarginModel` (see [PineScript to native C++](pages/pine-to-native.md#pine_to_native_map_margin)).

### Risk

The generated strategy declares the six `strategy.risk.*` limits through
`PineStrategyHost::set_pine_risk_direction`, `set_pine_risk_max_position_size`,
`set_pine_risk_max_drawdown`, `set_pine_risk_max_intraday_loss`,
`set_pine_risk_max_cons_loss_days` and `set_pine_risk_max_intraday_filled_orders`;
the order machine keeps them. When one of the last four is reached, an order
closes everything that is held, and as long as the limit holds, no new call trades.
Orders that already wait stay: they can still trade and open a position
([rule 22](order-machine.md)).

| Pine limit                                            | Effect                                                                                                        |
| ----------------------------------------------------- | ------------------------------------------------------------------------------------------------------------- |
| `strategy.risk.allow_entry_in` | Block entries against the allowed direction at their call; units that close the opposite position stay.       |
| `strategy.risk.max_position_size` | An entry gets at most what the limit leaves, its own waiting units counted. Above the limit an entry call opens a trade below zero for the excess. |
| `strategy.risk.max_drawdown` | Reached when a fill that ends units leaves the equity below its peak by the limit (money or % of the peak). It holds for the rest of the run. |
| `strategy.risk.max_intraday_loss` | Reached when the equity has fallen by the limit (money or %) from that of the risk day's first look. It holds for the rest of the day. |
| `strategy.risk.max_cons_loss_days` | Reached at the end of the last of that many losing days in a row. It holds for the rest of the run. |
| `strategy.risk.max_intraday_filled_orders` | Reached when that many orders have filled in one risk day. It holds for the rest of the day. |

For timed sessions, a risk day begins on the first bar of a session.
In the symbol's `session` field, not `session_display`, a comma starts a
new session and `U` joins another piece to the same session. After the
fill limit is reached, the first order allowed is the one called at the
close of the new session's first bar. A call on the previous bar still
belongs to the old day even if it would fill at the new open.
An overnight session belongs to the next listed trading date, so `U`
can join Friday evening to Monday morning. Continuous or unset sessions
roll at midnight in the exchange time zone.

A day loses if the equity at its end, open profit included,
is below that of the day before. The daily loss limit and the
losing-day streak use the same risk day.
The example for the filled-order limit assumes regular hours
and an unchanged session schedule.

None of these limits is a `StrategyOverrides` key; the generated strategy sets them.

### Trade accessors

`strategy.closedtrades.*` accessors are wired (defined inline on `BacktestEngine`):

```
profit, profit_percent, commission,
entry_bar_index, exit_bar_index,
entry_comment, exit_comment, entry_id, exit_id,
entry_price, exit_price, entry_time, exit_time,
size, max_runup, max_runup_percent, max_drawdown, max_drawdown_percent
```

PineForge keeps every closed trade, as TradingView does in a run over a chosen range,
so `strategy.closedtrades.first_index` is always 0. On the chart itself TradingView
keeps the newest 9,000 trades and counts from there.

`strategy.opentrades.*` accessors mirror the closed set minus the four
`exit_*` fields (exits do not exist for an open trade):

```
profit, profit_percent, commission,
entry_bar_index, entry_comment, entry_id, entry_price, entry_time,
size, max_runup, max_runup_percent, max_drawdown, max_drawdown_percent
```

Pine v6 has no `strategy.closedtrades.direction(...)` /
`strategy.opentrades.direction(...)` accessor — direction is encoded in
the sign of `size` (positive = long, negative = short), and the support
checker rejects any user code that calls a `direction(...)` accessor.

Aggregate strategy state methods are also defined on the engine:
`net_profit / gross_profit / gross_loss` (and `_percent` variants),
`avg_trade / avg_winning_trade / avg_losing_trade` (and `_percent`),
`count_wintrades / count_losstrades`, `current_equity`,
`open_profit(price)`, `open_trades_capital_held`, and
`signed_position_size`. The Pine source host additionally exposes
`margin_liquidation_price()` as a source-level projection; a native host does
not have it.

### Bar metadata helpers

`BacktestEngine::_decompose_bar_time()` decomposes
`current_bar_.timestamp` (UTC) into
`{ year, month, dayofmonth, hour, minute, second, dayofweek, weekofyear }`
and individual scalar accessors (`_bar_year()`, `_bar_hour()`, …) are
exposed for the consumer to read. A `Bar` stores a single `int64_t`
timestamp; the Pine host's `time_close()` answers the chart bar's close
from the session calendar (`pine_time_close` on the chart's trading hours and
`syminfo.timezone`), and inside a request payload the requested bar's: from
the same hours for the chart's own symbol, the feed's own for another symbol.
A chart bar of several days, weeks or months closes with the last session that
takes place in it, also where a run joins it from shorter bars
(`tests/test_bar_close_on_listed_days.cpp`). A run that joins bars of several
weeks or months from shorter ones begins its count anew in each year, as
requests and `time()` do (`tests/test_joined_chart_periods.cpp`).

`barstate` flags the runtime tracks (`barstate_islast_` on the Pine host, the
tick flags on its language state):

- `is_first_tick_` / `is_last_tick_` — the Pine host's tick flags (`PineLanguageState`): a script bar's calculation runs at its terminal sub-bar (every bar without the magnifier) with both set.
- `barstate_islast_` — last script bar in the run.

Pine v6 exposes seven `barstate.*` flags. The consumer compiler maps them onto the
three engine flags above and onto the phase of a stream (`stream_is_realtime()`),
whose warmup is history and whose new bars are realtime. The values in batch mode
are approximations:


| Pine v6 flag                      | PineForge batch-mode value                               | In a stream |
| --------------------------------- | -------------------------------------------------------- | ----------- |
| `barstate.isfirst`                | `bar_index == 0` (handled by the consumer compiler).     | the same |
| `barstate.islast`                 | `barstate_islast_`: true on the run's final bar.          | false in the warmup, true on every new bar |
| `barstate.ishistory`              | always `true` (every bar is historical in batch mode).   | true in the warmup, false on every new bar |
| `barstate.isrealtime`             | always `false`.                                          | false in the warmup, true on every new bar |
| `barstate.isnew`                  | always `true`.                                           | true at a bar's first calculation |
| `barstate.isconfirmed`            | always `true`.                                           | true at a bar's closing calculation |
| `barstate.islastconfirmedhistory` | `barstate_islast_` (codegen warns it approximates).       | true on the warmup's last bar only |


`calc_on_order_fills` is modelled: the Pine adapter recalculates the script
after each fill, with TradingView's script-state rollback. On a live feed a
script that declares `calc_on_every_tick` is calculated on the running bar, too;
see "`varip` and realtime tick semantics" below.

## Technical Analysis (`namespace ta`)

Every TA class exposes both `compute(...)` (advance state, push history)
and `recompute(...)` (re-run on the same bar — used by the magnifier
and security intrabar paths so a TA's permanent state is not disturbed).
State is owned per instance; the consumer compiler allocates one
instance per call site.

A length that is neither a constant nor an input is the source layer's
(`include/pineforge/source/pine_ta_length.hpp`): a simple length, fixed for
the run, builds the class from the call site's first execution
(`FirstCallBound`); a series length re-windows `ta.highest`, `ta.lowest`,
`ta.highestbars` and `ta.lowestbars` at every call (`SeriesHighest`,
`SeriesLowest`, `SeriesHighestBars`, `SeriesLowestBars`);
`ta.pivothigh` and `ta.pivotlow` take both strengths at every call
(`SeriesPivotHigh`, `SeriesPivotLow`) and answer `na` where one is `na` or
negative;
`ta.supertrend` keeps its first execution's factor (`PineSupertrend`); a length of 0, a
negative length or `na` stops the run. A series length for `ta.percentile_nearest_rank`
appends the source at every call of its site and ranks the last `length`
appended values (`SeriesPercentileNearestRank`). A call inside an `if`
appends only when it runs; no TradingView recording shows that shape, or the
replay of the kept values when the length changes.

A series-length window has no lookback limit by default, where TradingView
stops a script whose window reaches more than 15,000 bars back: see
"Deliberate differences from TradingView" below.

`PineEma`, `PineTsi`, `PineMacd`, `PineKc` and `PineKcw` in the same header
(`pineforge/source/pine_ta_length.hpp`) compute the values of `ta::EMA`,
`ta::TSI`, `ta::MACD`, `ta::KC` and `ta::KCW` and stop the first call with an
`na`, zero or negative length.

### Tuple-returning TA classes


| Class        | Result struct      | Fields                                  |
| ------------ | ------------------ | --------------------------------------- |
| `MACD`       | `MACDResult`       | `macd_line`, `signal_line`, `histogram` |
| `BB`         | `BBResult`         | `middle`, `upper`, `lower`              |
| `KC`         | `KCResult`         | `middle`, `upper`, `lower`              |
| `Supertrend` | `SupertrendResult` | `value`, `direction`                    |
| `DMI`        | `DMIResult`        | `diplus`, `diminus`, `adx`              |


`Stoch::compute(src, high, low)` returns Pine v6's official single
stochastic value. `%K / %D` smoothing is explicit Pine code, e.g. assign
the result to `k` and compute `d = ta.sma(k, length)`.

### Single-value TA classes

Moving averages and smoothing (`src/ta_moving_averages.cpp`): `SMA`,
`EMA`, `RMA`, `WMA`, `HMA`, `VWMA`,
`ALMA(length, offset=0.85, sigma=6.0, floor=false)`, `SWMA` (period-4
symmetric weights). `ALMA`'s `floor` centres the Gaussian at
`floor(offset * (length - 1))` instead of `offset * (length - 1)`, Pine's
`ta.alma(..., floor)`; omitting it is the unfloored ALMA, value for value
(`PF_ALMA_HAS_FLOOR`, `tests/test_ta_alma_floor.cpp`).

Oscillators / momentum (`src/ta_oscillators.cpp`): `RSI`, `Stoch`,
`CCI`, `MFI`, `Mom`, `ROC`, `CMO`, `TSI(short_length, long_length)`,
`WPR`, `COG`, `RCI`; (`src/ta_volatility_trend.cpp`): `TR`, `ATR`.

Bands / channels / widths (`src/ta_volatility_trend.cpp`): `BB`, `KC`,
`BBW`, `KCW`. `KC`'s middle band is the EMA of its source on every bar,
`ta::EMA`'s value included on the first bar; its range is the true range
against the previous bar's close (`na` where that close is, as `ta.tr` is),
so the upper and lower bands, and `KCW`, are `na` until the range EMA has a
value (`tests/test_ta_kc_basis.cpp`). `KC(length, mult, use_true_range =
true)` and `KCW(length, mult, use_true_range = true)` take Pine's
`useTrueRange`: `false` averages `high - low` instead, which has a value on
the first bar (`PF_KC_HAS_USE_TRUE_RANGE`, `tests/test_ta_kc_range.cpp`).

Trend / pivots (`src/ta_volatility_trend.cpp`): `Supertrend(factor, atr_period)`,
`DMI(di_length, adx_smoothing)`, `SAR(start, increment, maximum)`;
(`src/ta_extremes_volume.cpp`): `PivotHigh(left, right)`, `PivotLow(left, right)`.

Cross / state machines (`src/ta_oscillators.cpp`): `Crossover`,
`Crossunder`, `Cross`, `Change(max_length=1)`, `Rising(length)`,
`Falling(length)`; (`src/ta_misc.cpp`): `BarsSince`,
`ValueWhen(max_occurrence=1)`. `Change::compute`
takes a `double src`; Pine v6's `ta.change` also accepts a bool source
(returns true on flip). The consumer compiler is responsible for
casting bool → 0.0 / 1.0 before feeding the runtime, since the runtime
class itself is numeric only.

Statistical / windowed — split across three files:
(`src/ta_volatility_trend.cpp`): `StdDev`, `Variance`, `Dev` (mean
absolute deviation); (`src/ta_extremes_volume.cpp`): `Median`, `Mode`,
`Range`, `Highest`, `Lowest`, `HighestBars`, `LowestBars`;
(`src/ta_misc.cpp`): `PercentRank`, `PercentileNearestRank`,
`PercentileLinearInterpolation`, `Correlation`.

Volume indicators (`src/ta_extremes_volume.cpp`): official `ta.vwap(...)`
is a function backed by `VWAP`, in both forms. The single-value form maps
to `VWAP::compute / recompute`; Pine v6's 3-tuple form
`[vwap, upper_band, lower_band] = ta.vwap(source, anchor, stdev_mult)` is
backed by the `VWAPBands` wrapper class (`ta.hpp`), which routes the
standard `compute / recompute` dispatch to
`VWAP::compute_bands / recompute_bands` with the construction-time
`stdev_mult` (see `tests/test_vwap_bands.cpp`). `VWAP` restarts its
accumulation when the symbol's session day changes, which is Pine's default
anchor. Any other anchor is `AnchoredVWAP`: `compute(src, volume, anchor)`
restarts the sums on every bar whose `anchor` is true (that bar is the first
of the new accumulation) and answers `na` until the first such bar;
`compute_bands(src, volume, anchor, stdev_mult)` is the 3-tuple form with a
per-bar multiplier, and `AnchoredVWAPBands(stdev_mult)` wraps it for the
standard `compute / recompute` dispatch. The arithmetic is `VWAP`'s, so an
anchor on exactly `VWAP`'s reset bars (and on the first bar) reproduces it
bit for bit; `PF_VWAP_HAS_ANCHOR_INPUT` marks the forms' presence (see
`tests/test_ta_anchored_vwap.cpp`). Official `ta.obv`,
`ta.accdist`, `ta.nvi`, `ta.pvi`, `ta.pvt`, `ta.wad`, `ta.wvad`, and
`ta.iii` are series variables backed by `OBV`, `AccDist`, `NVI`, `PVI`,
`PVT`, `WAD`, `WVAD`, and `III`. Parenthesized call forms such as
`ta.obv()` are rejected by PineForge's support checker because they are
not Pine v6 functions.

Cumulative / chart-extreme (`src/ta_extremes_volume.cpp`): `Cum`,
`AllTimeMax`, `AllTimeMin`.

Linear regression (`src/ta_misc.cpp`): `Linreg(length).compute(src, offset)`.

### `ta::TR` first-bar behaviour

`TR(bool handle_na=false).compute(high, low, close)` matches Pine v6's
`ta.tr(handle_na)` split. With the default `handle_na=false`, the first
bar returns `na`; with `handle_na=true`, the first bar falls back to
`high - low`. The property form `ta.tr` maps to the default form.

### `pivot_point_levels(method, high, low, close)`

Free function in `namespace ta`. The runtime returns Pine v6's
documented 11-slot order:
`P, R1, S1, R2, S2, R3, S3, R4, S4, R5, S5`. Levels absent from the
selected method are `na<double>()`. Current runtime inputs are
`method, high, low, close`; the official Pine `anchor` / `developing`
parameters are handled by the consumer compiler layer when present.
Traditional, Fibonacci, Classic and Camarilla are `PivotPointLevels`'
formulas bit for bit. Woodie and DM throw `std::invalid_argument`,
because this signature carries neither the next period's open that
Woodie's pivot weights nor the period's own open that DM compares with
the close. Up to version 1.16.0 both gave an approximation here. The
overload
`pivot_point_levels(method, open, high, low, close, next_open)` takes both
and computes every type exactly as `PivotPointLevels` does (the
source arithmetic correction).

### `PivotPointLevels` — pivot levels of an anchored period

`PivotPointLevels::compute(type, anchor, developing, open, high, low, close)`
(and `recompute`, with the same arguments) is the stateful form of Pine's
`ta.pivot_point_levels(type, anchor, developing)`. `type` is a
`PivotLevelsType` or one of the six names (`pivot_levels_type(name)`, which
refuses any other name with `std::invalid_argument`). A period runs from an
anchored bar (bar 0 before the first anchor) to the bar before the next
anchored bar, aggregated as its first open, highest high, lowest low and last
close (finite values only). With `developing = false` it answers the levels
computed on the last anchored bar from the period that bar closed -- Woodie
with that bar's own open, the open of the period the levels are for -- and
holds them until the next anchored bar (`na` before the first). With
`developing = true` it recomputes the levels of the period in progress on
every bar; Woodie has no developing levels, and that pair throws
`std::runtime_error`, which fails the run like any exception out of a script
callback (`strategy_get_last_error` carries the text). The formulas are the
standard definitions, operation by operation (Traditional `R3 = P * 2 + (H -
2 * L)`, ..., `S5 = P * 4 - (4 * H - L)`; Woodie `P = (H + L + 2 * open) /
4`, `R3 = H + 2 * (P - L)`, `R4 = R3 + (H - L)`; DM's `X` on the period's
open against its close). Anchored on every bar with `developing = false` it
equals the six-argument free function above for every level of every type,
and the four-argument one for every type but Woodie and DM
(`PF_PIVOT_LEVELS_HAS_ANCHOR`, `tests/test_ta_pivot_point_levels.cpp`).

## Math (`<pineforge/math.hpp>`)

The runtime exposes only two pieces under math:


| Symbol                                            | Signature                                    | Notes                                                                                                          |
| ------------------------------------------------- | -------------------------------------------- | -------------------------------------------------------------------------------------------------------------- |
| `math::RandomStream`                              | class with `draw(min, max, seed, place)` / `draw(min, max, seed)` | The numbers of `math.random(min, max, seed)`, one object for each place in the script that calls it. The call with `place`, the number of that place, is for a seed that is fixed before the first bar, 0 if there is none; the other is for a seed that is worked out on each bar. |
| `math::Sum(length)`                               | class with `compute(src)` / `recompute(src)` | Rolling sum used to back PineScript `math.sum(source, length)`. `na` sources are ignored: output stays `na` until `length` non-`na` values exist, then retains the sum of the last `length` non-`na` values, including on `na`-input bars. |


Order-fill rounding to mintick lives on `BacktestEngine::round_to_mintick(price)`.
Every other Pine math function is the consumer compiler's responsibility
— the runtime intentionally provides no `abs`, `sqrt`, `sin`, `min` /
`max`, etc. PineForge's transpiler emits those inline against `<cmath>`.
Six come from the Pine adapter, because a C library ends in another digit than
TradingView now and then: `math.asin`, `math.acos`, `math.atan`, `math.cos`, `math.tan`
and `math.log10` (`<pineforge/source/pine_math.hpp>`).
A few results still do, such as those of `math.exp(-0.6)` and `math.cos(823974.5)`. It shows only
where a script prints every digit or asks whether two numbers are equal.

### The numbers of `math.random`

`math.random(min, max, seed)` gives `min + u * (max - min)`, where `u` is the
next number of Java's standard generator (`java.util.Random`, `nextDouble`)
that began with the seed. With the same seed these are TradingView's numbers.

- Each place in the script that calls `math.random` has a stream for each seed
  that it has met. The first call with a seed begins the stream, and a seed that
  comes back goes on where its stream stood. So `seed = bar_index + 1` gives the
  first number of each seed, bar by bar.
- As in Java, the low 48 bits of a seed count. A seed that is `na` draws the
  numbers of Java's seed 0.
- A function that is called from two places counts as two places. A request is a
  place of its own: it takes its numbers on the requested bars and begins with
  the first of them. A requested bar that is still open gives the same number
  each time it is worked out.
- Every execution takes the next number, so a loop gets a new number on every
  pass. The calculation after a fill (`calc_on_order_fills`) takes the next
  number too: no recalculation gives one back. For the ticks inside a forming
  bar the same is taken over from there; no recording shows it.
- `max` may lie below `min`. An end that is `na` gives `na`, and the number is
  taken all the same.
- The numbers count from the first bar the script runs on, so a run with a seed
  gives TradingView's numbers only when it begins on the same first bar as
  TradingView's chart.
- Without a seed, or with a 0 that is fixed before the first bar (a constant, an
  input, a `syminfo` value, a `var` that never changes), TradingView begins
  anywhere and cannot repeat its own run; ours begins at a fixed number for each
  place, so a run gives the same trades each time.
- A seed that is worked out on each bar and is 0 begins no stream: the place goes
  on with the stream that it drew from last, and before its first seed it draws
  from state 0 of the generator. So `seed = bar_index` gives 0.0000000000 on the
  first bar, and after it the first number of each seed.

## Strings (`<pineforge/str_utils.hpp>`)


| Helper                 | Signature                                | Behaviour                                                                                                                                                                                                                                     |
| ---------------------- | ---------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `pine_str_format`      | `(fmt, vector<string> args)`             | MessageFormat over text arguments: `{N}` and `{N,number,<style>}` insert `args[N]` as it is; text between single quotes is literal and `''` is one quote; a placeholder with no such argument, or whose index is not a number, is kept as written. |
| `str_format_values`    | `(fmt, vector<StrFormatValue> args)`     | The same, with number arguments: `{N}` renders a number as `#,###.###`, and `{N,number,<style>}` as its style (`integer`, `percent` ×100, `currency`, or a decimal pattern). Text and bool arguments are inserted as text.                   |
| `pine_str_format_time` | `(timestamp_ms, format, timezone)`       | Writes the time by a pattern of Java's `SimpleDateFormat`, with English names and weeks that begin on Sunday. A day before 15 October 1582 counts by the calendar of that time, in which every fourth year is a leap year. A run of one of the letters `GyYMLwWDdFEuaHkKhmsSzZX` is one field. A span in single quotes and every sign that is no letter, `%` too, stand as they are. Any other letter and an unmatched quote stop the run with TradingView's text and `pine_invalid_argument`. The timezone argument uses the run calendar's acceptance rules; a rejected name raises `pine_timezone_error` with `function=format_time` and the refused zone. A database lookup that cannot be carried out raises `out_of_memory` for a memory failure or `engine_unclassified_error` for another host failure instead. The error message for a refused name is TradingView's text with the engine's bar prefix, `Error on bar N: `, or `Error before the first bar: ` when no bar is being executed, and the arguments carry `bar_index`. Empty / `"UTC"` / `"Etc/UTC"` use `gmtime_r`; other accepted names swap `TZ` under `tz_util::ScopedTimezone` and use `localtime_r`. |
| `pine_str_match`       | `(source, regex_pattern)`                | Returns the whole first match, also when the pattern has capture groups. Empty string on no match. An invalid pattern, including syntax the regular-expression library does not support, stops the run with `pine_string_error` and reason `invalid_regex_pattern`. Memory failures reach `out_of_memory`; a pattern over the limits of the engine's regular-expression library stops the run with `pine_string_error` and reason `regex_resource_limit`, which is not retryable. Both stop messages begin with `Error on bar N: `, or `Error before the first bar: ` when no bar is being executed. |
| `pine_str_split`       | `(source, separator)`                    | Returns `vector<string>`. Empty separator yields one part for each UTF-16 unit of the source; an empty source yields one empty part.                                                                                                          |
| `pine_str_tostring`    | `(value, format_mode = "", mintick = 0, pricescale = 0)` | The value's shortest round-trip decimal digits, rounded half-up on those digits. `NaN` for a missing or infinite value, but `Infinity` or `-Infinity` for an infinite one in `"mintick"` and `NaNT` in `"volume"`; no sign on a value that rounds to zero. Modes: default (up to ten fraction digits, rounded by the exact value, an exact half to the even digit; with an exponent from 10^21 on and from 10^-21 down, `1E21` and `1E-21`), `"percent"` (two fraction digits, then `%`; the value is not scaled, and a missing one is `NaN%`), `"volume"` (K / M / B / T with up to three fraction digits; below a thousand, no fraction digits), `"mintick"` (rounds to the price unit, to no more than 2^63 of them, then to the tick, and writes as many places as the price scale has, an exact half to the even digit, so 0.3 at a tick of 0.25 renders `"0.25"` and 0.25 at a tick of 1/64 with a scale of 64 `"0.2"`; without a last argument the scale follows from the tick, a whole number at scale 1 stays as it is, and without a positive tick it is the default mode), or a pattern as Java's `DecimalFormat` reads it (`#.##`, `#.00`, `#,###`, `$#,##0.00;($#,##0.00)`, `0.###E0`, `#.##%`; with a `%`, and without a point as in `#E0`, the exact value is rounded, and a negative value that rounds to zero keeps its sign beside a text, `-0%` but `0`; a `‰` multiplies by 1000, with a point the rounded value). |


Enum-string lookup for `str.tostring(<enum_member>)` is implemented by
`pine_enum_str_at(table, n, idx)` (defined in `source/pine_policy_support.hpp`). An index
outside the table stops the run with `pine_array_error`, reason `index_out_of_bounds`.

Other string operations (`length`, `contains`, `replace`, etc.) are not
part of the runtime API — the consumer compiler emits those inline.

## Inputs

Inputs are stored as `std::unordered_map<std::string, std::string>` on
the engine. Generated strategy code reads them through typed getters
that use the Pine default when no override was supplied:

```cpp
double  get_input_double(const std::string& key, double  default_val) const;
int     get_input_int   (const std::string& key, int     default_val) const;
int64_t get_input_int64 (const std::string& key, int64_t default_val) const;
bool    get_input_bool  (const std::string& key, bool    default_val) const;
std::string get_input_string(const std::string& key, const std::string& default_val) const;
const Series<double>& get_input_source(const std::string& key,
                                       const Series<double>& default_series) const;
```

`get_input_bool` accepts `"true" / "1"` and `"false" / "0"`.
The numeric getters require a complete number in range: a decimal integer
for `get_input_int` and `get_input_int64`, or a finite number for
`get_input_double`. Malformed overrides stop the run with `setting_rejected`
and an error naming the input. `get_input_int64` backs 64-bit input payloads such
as `input.color` (packed ARGB). `get_input_source` backs `input.source`
runtime overrides: it resolves a native source name (`"open"`, `"high"`,
`"low"`, `"close"`, `"volume"`, `"hl2"`, `"hlc3"`, `"ohlc4"`, `"hlcc4"`)
to the engine's always-materialized source-series history, falling back
to the codegen-resolved default series when the key is absent or the
override is non-native.

The runtime is intentionally agnostic about the *kind* of input
(`input.float / .int / .bool / .string / .source / .color / .timeframe / …`);
all inputs are presented as strings and the typed getter at the call
site decides the parse. UI metadata (`group`, `inline`, `tooltip`,
`display`, `confirm`, `options`, `min / max / step`) has no runtime
backing.

## `request.security()`

The runtime owns same-symbol security computation and
the merge of another symbol's installed bars (below). Per-call state lives
in `SecurityEvalState`:

```cpp
struct SecurityEvalState {
    int sec_id;
    std::string tf;
    TimeframeAggregator aggregator;
    Bar current_bar;
    bool gaps_on, lookahead_on;
    bool lower_tf_requested;
    int lower_tf_ratio, lower_tf_seconds;
    int current_sub_bar_count;
    int64_t feed_count, eval_complete_count, eval_partial_count;
    bool lower_tf_array_requested;
    int lower_tf_sub_bar_index;
};
```

Lifecycle hooks the generated subclass implements:

- `configure_security_evaluators()` — called once at the start of `run(...)`; the subclass calls `register_security_eval(sec_id, requested_tf, input_tf, lookahead_on, gaps_on)` for each `request.security()` call site.
- `evaluate_security(sec_id, bar, is_complete)` — invoked by the runtime each time a security bar is ready (complete or partial under `lookahead_on`).
- `clear_security(sec_id)` — invoked when `gaps_on` produces an empty bar.

For `request.security_lower_tf(...)`, the generated subclass registers
with `register_security_lower_tf_eval(sec_id, requested_tf, input_tf)`
and reads `security_lower_tf_sub_bar_index(sec_id)` on each element so
it can clear and append to the returned array in earliest-to-latest
order.

Per-bar feed semantics (`feed_security_eval_state`):

- **Higher-TF requests** route input bars through `TimeframeAggregator`.
  - On a complete aggregated bar: `eval_complete_count++`, then `evaluate_security(...)` with `is_complete=true`.
  - On a partial bar with `lookahead_on`: `eval_partial_count++`, then `evaluate_security(...)` with `is_complete=false`.
  - With `lookahead_on` a run over history evaluates a period longer than the chart's once, with its final values, on the first chart bar that opens in it.
  - On a partial bar with `gaps_on`: `clear_security(sec_id)`.
  - Otherwise the partial bar is silently held until completion.
- **Lower-TF arrays** take the handed-in bars of each chart bar: the run's input or an auxiliary feed, joined to the requested timeframe where that is coarser. Each requested bar is fed as a complete update, and a chart bar without one clears the array.

No bars are made up. Where nobody handed in bars of the requested timeframe or
finer, `request.security` reads `na`, `request.security_lower_tf` gives an empty
array, and the run warns `request_bars_not_loaded` once per request.

`request.security_lower_tf` has no `lookahead` and no `gaps` argument, and
`register_security_lower_tf_eval` registers it with both off.

**Another symbol.** A site of another symbol registers with
`register_security_eval(sec_id, symbol, requested_tf, input_tf, lookahead_on,
gaps_on, ignore_invalid_symbol)` (`PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1`) and
reads that symbol's own bars, installed before the run through
`strategy_set_symbol_feed` / `_feed_column` / `strategy_set_symbol_facts`.
With `PINEFORGE_HAS_SYMBOL_SECURITY_LOWER_TF_EVAL_V1`, generated code can call
`register_security_lower_tf_eval(sec_id, symbol, requested_tf, input_tf, ignore_invalid_symbol)`
to get an empty array on each bar for an invalid symbol when the last argument
is true, or `request_symbol_invalid` when it is false or omitted.
Its `session` fact gives the local hours (`1700-1600` or `24x7`, for example) and
`session_kind` their kind. Without hours the day starts at local midnight, and a
request of minutes or hours that reads a `session` flag stops the run.
When a chart bar opens, the source host takes every bar of that feed that has
closed by the chart bar's close (`lookahead_off`) or opened by its open
(`lookahead_on`), in order, each with the close the feed gives it, whether the
chart's bars came in as they are or are cut from finer ones. It runs the payload
on each in the requested context -- its own history, `bar_index`, `time_close` and
`syminfo.*` -- and fails the run closed, naming the symbol and the timeframe,
when no feed is installed. On a D, W or M chart it judges the
merge against the chart bar's own `time` and `time_close`, as TradingView
does, where the calendar reads a daily label stamped in its session's break
(17:00 in New York, for example) as the session that closes at it
(`tests/test_foreign_break_stamp_tapes.cpp`). See
[Native engine, "Instrument feeds: another symbol's bars"](pages/native-engine.md#instrument-feeds-another-symbols-bars).

A symbol that the script works out on each bar has no site. For each such symbol
generated code asks for a cursor with `make_runtime_security_cursor(symbol,
timeframe, lookahead, gaps, lower_array, heikinashi, ignore_invalid_symbol)`. It
reads the symbol's bars by the same rules and in the same requested context, with a
history of its own. An empty text and the chart's own symbol read the chart's bars.
For an array the cursor hands the bars before the chart bar over as incomplete: they
move the expression's history on and are no elements. A symbol without a feed stops
the run on the first bar that reads it.

`request.security_lower_tf(...)` is supported for lower
timeframes that are a whole multiple of the handed-in bars, for the chart's
symbol and for another one. It returns an
array whose elements are ordered earliest-to-latest within the chart bar,
matching Pine v6's documented return shape. The elements are numbers, bools,
strings, colors or objects of a type of the script whose fields are such values
or objects of them; a tuple gives an array for each of its parts.

`validate_security_timeframes(input_tf)` runs at the start of `run(...)`
and throws when:

- a request exists but `input_tf` is empty, or
- a `request.security_lower_tf` TF is longer than the chart's, or is coarser than the handed-in bars and no whole multiple of them.

Beyond that, the runtime checks the symbol argument only for another
symbol's site (no installed feed fails the run, naming the symbol and the
timeframe; `ignore_invalid_symbol` reads `na`) and rejects no other
`request.*` variant — those rejections live in the surrounding compiler
layers.

## Bar magnifier

With a feed finer than the chart, the bar magnifier walks TradingView's own
intrabars at TradingView's intrabar timeframe (a 15-minute chart walks
2-minute bars), each owned by the chart bar holding its last minute
(`tradingview_magnifier_bars`, `source/magnifier_intrabars.hpp`). With the
chart's own bars only, it samples each bar's OHLC path.

`MagnifierDistribution` has six modes (in `magnifier.hpp`):


| Mode                  | Sample placement                                              |
| --------------------- | ------------------------------------------------------------- |
| `UNIFORM`             | Equal arc-length spacing along the OHLC path.                 |
| `COSINE`              | Dense at both ends of the whole path.                         |
| `TRIANGLE`            | Dense in the middle of the whole path.                        |
| `ENDPOINTS` (default) | Always include exact O, H, L, C with uniform fill in between. |
| `FRONT_LOADED`        | Density near `O`.                                             |
| `BACK_LOADED`         | Density near `C`.                                             |


`sample_price_path(bar, n, dist)` samples at least 2 points and always
emits exactly `O` first and `C` last. The middle leg sequence is `O → H → L → C` when the open is closer to high, otherwise `O → L → H → C`
(ties go low-first).

`sample_price_path_volume_weighted(bar, base, mean_volume, min=2, max=64, dist)`
scales sample count by `bar.volume / mean_volume`, clamped to
`[min, max]`. The native execution consumer precomputes the per-bar mean
volume so each sub-bar's tick density is relative to its own script bar's
average. The toggle is
`set_magnifier_volume_weighted(bool)`.

The kernel matches orders over every sub-bar of a magnified script bar;
the Pine host runs the script once, at the terminal sub-bar
(`is_first_tick_` and `is_last_tick_` are set there), so generated
`on_bar(...)` advances series history exactly once per script bar.

## Series, Bar, and `na`

`Series<T>` (template in `series.hpp`):

```cpp
template<typename T> class Series {
    void push(T value);     // new bar — newest at the front
    void update(T value);   // overwrite current bar (magnifier intrabar)
    T operator[](int k) const;  // 0 = current, k >= 1 = k bars ago, out-of-range -> na<T>()
    T current() const; int size() const; void clear();
};
```

`max_len` defaults to 500; out-of-range or negative offsets return `na<T>()`.

`Bar`:

```cpp
struct Bar { double open, high, low, close, volume; int64_t timestamp; };
```

`timestamp` is Unix milliseconds. There is no separate close timestamp
at the storage layer.

`na`:

```cpp
template<typename T> T na();         // double -> NaN, int -> INT_MIN, int64_t -> INT64_MIN, bool -> false
inline bool is_na(double v);          // std::isnan
template<typename T, ...> bool is_na(T v);  // integer overload (== the type's minimum)
```

## Color

`pine_color::*` holds 17 named ARGB constants. Helpers:

- `new_color(c, transp)` — set the alpha byte to the whole number nearest `255 × (100 − transp) / 100`, clamped to 0–255 (an `na` transparency is fully transparent).
- `r(c)`, `g(c)`, `b(c)` — channel bytes.
- `t(c)` — recover `transp` (0–100) from the alpha byte.

Drawing objects are data in `drawing.hpp` (see the summary table); the runtime has no charting or rendering types.

## Timeframes

`tf_to_seconds(tf)` covers minute strings (`"1"`, `"5"`, `"60"`, `"240"`, …),
day strings (`"D"`, `"1D"` → 86400), week strings (`"W"`, `"1W"` → 604800),
and second strings (`"S"`, `"1S"` → 1). A valid month count is multiplied by
`kNominalSecondsPerMonth`, with `-1` if the result exceeds `int`. For its
clocks, the engine returns `-1` for all months and for positive day or week
counts whose seconds exceed `int`. This flag is not a feed key: `"3551W"`
and `"M"` can supply different prices.
Any other text, such as `"4H"`, `"1.5D"` or `"0"`, is refused:
`Cannot parse resolution '4H'. - Invalid format`. In a Pine script this stops the run.
`timeframe.in_seconds()` has other words there, which come from the converted script:
`Invalid value of the 'period' argument ('4H') in the 'timeframe.in_seconds()' function.`
`tf_multiplier`, `tf_is_intraday / _daily / _weekly / _monthly / _seconds`
are inline string predicates.

`tf_change(prev_ms, curr_ms, tf)` and `crosses_boundary(prev_ms, curr_ms, period)` detect a timeframe or calendar boundary; they read a calendar count by its unit alone (`"2D"` as `"D"`). `tf_change` takes a time of zero as unknown and answers `false`.
Pine's `timeframe.change(tf)` is answered by the Pine host (`PineStrategyHost::tf_change`): an N-day timeframe (`"2D"`, `"3D"`, …) is compared by TradingView's N-day periods, N trading dates
counted from the year's first (`tests/test_n_day_chart_timeframe.cpp`), and a single day by the opening that `time("D")` gives, so a bar outside the hours begins nothing (`tests/test_change_where_time_opens.cpp`), and behind a bar that came after an early close the next day begins without a change (`tests/test_bars_behind_an_early_close.cpp`). Several weeks or months (`"2W"`, `"3M"`, …) are compared by their trading dates: each year counts its weeks from its first Monday and its months from January, and `time(tf)` and `time_close(tf)` read the same periods (`tests/test_counted_weeks.cpp`). Every other timeframe goes through `tf_change` on the symbol's timezone and session. `time(tf)` and `time_close(tf)` of an N-day timeframe read the same periods (`PineStrategyHost::pine_time`, `tests/test_n_day_time.cpp`, `tests/test_n_day_time_daily_chart.cpp`): `time()` is the opening of the first trading date; `time_close()` is the next period's opening on a chart shorter than a day, and the end of the last date's session on a daily or longer one. Hours written in the call count days of their own (see Time / Session / Timezone).

`tf_ratio(input_tf, target_tf)` returns:

- `> 1` for ratio aggregation,
- `1` for same TF,
- `-1` for calendar aggregation (including week and day counts past the seconds limit),
- `-2` when the target TF is finer than the input.

`detect_timeframe(bars, n, max_samples=100)` returns the most frequent
distance between the bars as a TV-style TF string, and an empty text where
that is no timeframe or can't be told from another one: the run then asks for it.

`TimeframeAggregator` runs in three modes:

- `PASSTHROUGH` (default constructor),
- `RATIO` (constructor `(int ratio)` — every `ratio` input bars produce one output bar),
- `CALENDAR` (constructor `(target_tf, input_tf)` — aggregate to day / week / month boundaries).

`feed(bar)` returns an `AggregatedBar { Bar bar; bool is_complete; int sub_bar_count; }`.

## Time / Session / Timezone

`pine_time(bar_ms, tf, session, tz, chart_tf)` and
`pine_time_close(...)` return Unix milliseconds, or `na<int64_t>()` when
no bar of `tf` built on the requested session holds the bar (TradingView
semantics for filtered sessions). They handle session string parsing and
timezone conversion internally. A session argument builds its own bars, in
its timezone (the explicit one, else `syminfo.timezone`): a D bar runs
from a session day's first window open to its last close, a W or M bar
from the first session day of its week or month to the next one's, and an
intraday bar opens at each window's open
(the private fixture set `session_period`); the chart's own `time_close` on an
intraday chart follows that grid over the chart's trading hours. A close is the boundary
itself: on an intraday chart a W or M closes where the next one opens, on
a daily chart at its last traded close (the private fixture set `time_close_function`).
A 24-hour session's day in a zone with daylight saving runs from one
wall-clock open to the next, 23 or 25 hours across a switch
(the private fixture set `dst_day_close`).

A timezone beside an empty session, as in `time("D", "", "America/New_York")`,
reads the symbol's usual hours in that timezone as if the call had written them,
so neither its holidays nor its early closes count. Hours with a night apart in
front of the day stay on the symbol's clock
(`tests/test_hours_beside_a_zone.cpp`).

Over several days, as in `time("2D", "0930-1600")`, a session argument counts
its own days: every weekday that the text names, holidays too, from 1 January
of each year. Such a bar opens and closes as a W or M bar does. In a run, a
call of several days, a week or a month with hours of its own skips a period
if no bar opens in it before the hours of its last day end: the call is `na`
until the next period opens, and shows that one on every bar
(`PineStrategyHost::shows_text_period`, `tests/test_text_hours_periods.cpp`).

`tz_util::ScopedTimezone(tz)` holds a per-image mutex for its entire RAII
scope, including the caller's `localtime_r` / `mktime` decomposition.
Under that lock it compares the normalized target with the actual
`getenv("TZ")` value, skipping `setenv` / `tzset` only when they match.
`TZ` is intentionally left in place when the guard ends. Reading the actual
environment fixes sequential timezone switches between independently linked
engine images: one image observes the preceding image's switch before its
next conversion. Valid per-zone interval cache hits still avoid libc and
the lock.

The mutex serializes guarded conversions within one engine image (covered
by `tests/test_timezone_concurrency.cpp`). Independently linked images have
separate mutexes, so atomicity of parallel conversions across images
remains an open product issue. `tests/test_timezone_multi_module.py` covers
the sequential two-image sequence and its same-image control.

## Matrices

`PineMatrix` wraps `Eigen::MatrixXd`. Member surface:


| Group            | Methods                                                                                                                                                             |
| ---------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Construction     | `new_(rows, cols, init_val=0)` (static)                                                                                                                             |
| Access           | `get`, `set`, `fill`, `row`, `col`, `rows`, `columns`                                                                                                               |
| Row / column ops | `add_row(idx, values)`, `add_col(idx, values)`, `remove_row`, `remove_col`, `swap_rows`, `swap_columns`                                                             |
| Transform        | `copy`, `submatrix(from_row, to_row, from_col, to_col)`, `reshape(rows, cols)`, `reverse`, `transpose`, `sort(column, ascending=true)`, `concat(other, horizontal)` |
| Aggregation      | `avg`, `min`, `max`, `mode`, `sum`                                                                                                                                  |
| Arithmetic       | `sum(other)`, `diff`, `mult`, `pow(n)`                                                                                                                              |
| Linear algebra   | `det`, `inv`, `pinv`, `rank`, `trace`, `eigenvalues`, `eigenvectors`                                                                                                |
| Kronecker        | `kron(other)`                                                                                                                                                       |
| Count            | `elements_count`                                                                                                                                                    |
| Predicates       | `is_square`, `is_identity`, `is_diagonal`, `is_antidiagonal`, `is_symmetric`, `is_antisymmetric`, `is_triangular`, `is_stochastic`, `is_binary`, `is_zero`          |


`eigenvalues` and `eigenvectors` return what TradingView returns. A symmetric
matrix gives its eigenvalues in falling order and unit vectors in the same
order. Any other matrix keeps the order of the calculation, and its vectors
are not scaled to length 1. A complex pair gives its real part twice and the
real and imaginary parts of its vector in two columns. With large entries, a
million for example, two real eigenvalues can come back as such a pair:
TradingView's limit for a pair is a fixed 1e-12, and the engine keeps it.

`sort` moves whole rows. In ascending order rows with equal cells keep their
order, and missing floats and whole numbers come last; descending order is
that list read backwards. Infinities sort by value.

A cell of a product adds its terms one after the other, from the first to the
last, so its last digit is the same on every processor.

`pow` uses repeated squaring: for example, the seventh power of `m` is
`(m × m⁴) × m²`. `pow`, `inv` and `det` calculate with missing and infinite
cells. A pivot of magnitude below 1e-11 makes a matrix singular:
`det` then returns 0 even if a cell is missing, and `inv`
stops the run with `pine_matrix_error` (`matrix.inv`, `singular_matrix`).

For a nonsingular square matrix `pinv` gives the same result as `inv`.
A matrix `m` that isn't square gives `mᵀ × (m × mᵀ)⁻¹`, unless `m × mᵀ` is
singular by the same limit. With more rows than columns it always is, but with
large cells rounding can hide that, and then the result is as coarse as
TradingView's. The product `m × mᵀ` counts as a matrix: under a script's limit
of 100,000 cells `m` has at most 316 rows, but any number of columns.
All others go by their singular values, without those that are only rounding:
those not greater than the largest one times the longer side times 2^-52, and
those not greater than 2^-511. `pinv` calculates with missing and infinite cells
on each of these ways.

On a square matrix with a missing or infinite cell, `eigenvalues` and
`eigenvectors` stop the run with `pine_matrix_error` (`missing_element`).
The same code applies to `rank` on a matrix with more rows than columns
and to an index outside the matrix. Only the place of a new row or column
and the ends of `submatrix` may also lie right behind the last one.
An empty matrix takes a first row or column of any length.

Two matrices whose sizes don't fit stop the run with `pine_matrix_error`, too:
`sum` and `diff` need the same number of rows and of columns, `mult` as many
rows in the second matrix as the first one has columns.

The element type is fixed to `double`. UDT-typed matrices are not
runtime-supported (see "Not implemented anywhere" below).

## Runtime diagnostics

`fill_report(ReportC*)` populates:


| Field                                                                                                    | Meaning                                                                                               |
| -------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------- |
| `total_trades`, `trades`, `trades_len`, `net_profit`                                                     | Closed trade summary; `trades` is heap-allocated `TradeC[]`, freed via `free_report`.                 |
| `input_bars_processed`, `script_bars_processed`                                                          | Bar counters from the `run(...)` loop.                                                                |
| `magnifier_sub_bars_total`, `magnifier_sample_ticks_total`                                               | Magnifier work counters (sub-bars consumed × ticks sampled).                                          |
| `input_tf_seconds`, `script_tf_seconds`, `script_tf_ratio`, `needs_aggregation`, `bar_magnifier_enabled` | TF / aggregation diagnostics for the run.                                                             |
| `security_feeds_total`, `security_eval_complete_total`, `security_eval_partial_total`                    | Aggregate `request.security` counters.                                                                |
| `security_diag`, `security_diag_len`                                                                     | Per-security `SecurityDiagC { sec_id, feed_count, eval_complete_count, eval_partial_count }`.         |
| `trace`, `trace_len`, `trace_names`, `trace_names_len`                                                   | Optional per-bar trace records and interned trace-name table, populated only when tracing is enabled. |


Each `TradeC` carries
`entry_time / exit_time / entry_price / exit_price / pnl / pnl_pct / is_long / max_runup / max_drawdown / qty / commission / entry_bar_index / exit_bar_index / open_at_end`
(where `max_runup` / `max_drawdown` are the whole trade's peak favorable /
adverse excursions in account currency, net of entry fees). `ReportC` also
carries `metrics`, `equity_curve` and `broker_state_hash`.

## Logging and runtime errors

`log.hpp` exposes four functions; the first three stand in the library:

```cpp
void pine_log_info(const std::string& msg);     // stderr "[INFO] "
void pine_log_warning(const std::string& msg);  // stderr "[WARN] "
void pine_log_error(const std::string& msg);    // stderr "[ERROR] "
inline void pine_runtime_error(const std::string& msg); // throws std::runtime_error
```

The runtime itself raises `std::runtime_error` from
`validate_security_timeframes`.

## What the runtime does not implement

The two lists below distinguish between *PineForge does not support
this at all* and *the runtime has no module for this, but PineForge
supports it via the consumer compiler's emitted code*.

### Runtime present — consumer compiler owns conservative boundaries

- Pine `map<K,V>` has a dedicated `PineMap<K,V>` template runtime in
  `map.hpp`. It implements map-ID aliasing, `map.copy()` container separation,
  insertion-ordered keys/values, typed missing results, null IDs, Pine-aware
  primitive keys, and a pair limit for each map with the typed RE10070 refusal.
  In a converted script it is 50,000 unless
  [a setting](pages/memory-management.md#memory_script_ends) says otherwise.
  Arenas grow in fixed steps and bucket tables scale with capacity.
  The transpiler emits this runtime for the maps of a script: keys of every
  simple type and enums, values of any type that an array holds, typed and
  inferred `na`, UDF/UDT parameter and return propagation, once-only receiver
  evaluation, pair iteration, a history, and supported checkpoint alias/rebind
  behavior. Public runtime snapshots remain deliberately limited to primitive
  values; the transpiler rejects maps of arrays, maps or matrices,
  incompatible inferred specializations, and other ambiguous paths instead of
  silently emitting incorrect C++.

### No runtime module — Pine surface still supported via consumer compiler

These features work in PineForge code today; the runtime simply does
not own a dedicated class or function for them. PineForge's transpiler
emits inline C++ against `<cmath>`, `<vector>`, and generated structs.

- Pine `array<T>` — emitted as `std::vector<T>` by PineForge's transpiler.
- User-defined types (UDTs) — emitted as plain C++ structs; nested fields and `array<UDT>` are also handled there.
- Most scalar `math.*` functions (`abs`, `sqrt`, `min`, `max`, trig, `round`, etc.) — PineForge emits these against `<cmath>` / inline expressions.
- Most `str.*` operations (`length`, `contains`, `replace`, `lower`, `upper`, `tonumber`, etc.) — PineForge emits these against `std::string`.

### Not implemented, or only in part

#### Drawing / charting / alerts

`plot`, `plotshape`, `plotchar`, `plotcandle`, `plotbar`, `plotarrow`,
`fill`, `hline`, `bgcolor`, `barcolor`, `table.*`, `polyline.*`, the visual
setters of `label.*` / `line.*` / `box.*` / `linefill.*` (their geometry is
runtime data, `drawing.hpp`), `alert(...)`, `alertcondition(...)`.

The transpiler takes these calls. Nothing is drawn and no alert is sent. A C++
host can keep values and events of its own for each bar
([Recorded outputs](outputs.md)).

#### `varip` and realtime tick semantics

- **Historical bars.** A bar is calculated once, so a `varip` keeps its value
  like a `var`. With `calc_on_order_fills` or `calc_on_every_history_tick` it
  can be calculated more than once: a `var` goes back before each calculation,
  a `varip` keeps its value.
- **A live feed.** A script that declares `calc_on_every_tick` is calculated on
  the running bar each time the feed marks a state of the chart
  (`strategy_stream_push_calculation`), and once more at the bar's close. Each of
  these calculations starts from the script as the bar before left it, and a
  `varip` keeps its value. Every
  other script is calculated at the close alone. See
  [Streaming](pages/streaming.md).
- **Refused.** `pineforge-live` takes a script that declares
  `calc_on_every_tick` with `--mode ticks` only, and no stream takes
  `calc_on_order_fills`.

#### Import / export / library system

A strategy can import a library whose source is handed in:
`transpile(source, libraries={...})` takes each one by its import path,
`<user>/<lib>/<version>`. Only the exports that the script reaches are inlined,
and a v5 library keeps v5's rules. An import of a built-in namespace that names
only built-ins is a no-op. A `library(...)` script itself, and `export` in a
strategy, are refused.

#### External `request.*` variants

These read data that the run has to hand in:

- `request.financial`, `request.dividends`, `request.earnings` and
  `request.splits` read recorded answers. `strategy_set_recorded_series` takes
  them by the key of the request
  (`<fn>|<symbol>|<field-or-id>|<period-or->|gaps_<on|off>|lookahead_<on|off>`):
  for each chart bar's open time the value that the call has there.
  `scripts/run_strategy.py` installs them from `PINEFORGE_REQUESTS_ROOT`.
- `request.footprint` reads the `delta()` of another symbol's footprint from a
  column of that symbol's bars, and nothing else.
- `request.economic`, `request.quandl` and `request.seed` have no such input.
- `request.currency_rate`, a request with `currency =`,
  `strategy.convert_to_account()` and `strategy.convert_to_symbol()` read the
  rates of a pair of currencies (`strategy_set_currency_rate_series`):
  [Configuration](pages/configuration.md), "Rates between any two currencies".

Without its data, a value of the first eight that only reaches plots, alerts,
tables or logs is `na`, and the run stops where any other is read. Without the
rate the run stops, too, or the request gives `na` with
`ignore_invalid_currency = true`. If no rate was handed in at all, the two
conversions give the amount back unchanged, with a warning.

## Deliberate differences from TradingView

Each entry in this section is a behaviour PineForge keeps different from
TradingView on purpose. An entry gives TradingView's behaviour, PineForge's
default, and every way to select TradingView's behaviour for a run.

### Lookback limit of series-length `ta.*` windows

A `ta.*` call whose length changes from bar to bar (a series length) reads a
window over the history of its own call site. TradingView limits how far back
that window may reach: a call that asks for more than 15,000 bars back stops
the script with a runtime error (RE10008). PineForge sets no limit unless the
run selects one, so the same call answers `na` until its window fills and the
script keeps running. [`CHANGELOG.md`](../CHANGELOG.md) records this default
under #931. Only series lengths are concerned: a call with a constant, input
or simple length builds a fixed-length class, which never reads this limit.

| Pine call with a series length | Adapter class and entry point | TradingView | PineForge default | Selecting TradingView's limit |
| --- | --- | --- | --- | --- |
| `ta.highest` | `SeriesHighest` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesHighest::compute` (`src/source/pine_ta_length.cpp`) | Runtime error RE10008 stops the script when the call asks for more than 15,000 bars back. | No limit. The call answers `na` while its context has fewer than `length` bars, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |
| `ta.lowest` | `SeriesLowest` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesLowest::compute` (`src/source/pine_ta_length.cpp`) | Runtime error RE10008 stops the script when the call asks for more than 15,000 bars back. | No limit. The call answers `na` while its context has fewer than `length` bars, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |
| `ta.highestbars` | `SeriesHighestBars` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesHighestBars::compute` (`src/source/pine_ta_length.cpp`) | Runtime error RE10008 stops the script when the call asks for more than 15,000 bars back. | No limit. The offset is `na` while its context has fewer than `length` bars, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |
| `ta.lowestbars` | `SeriesLowestBars` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesLowestBars::compute` (`src/source/pine_ta_length.cpp`) | Runtime error RE10008 stops the script when the call asks for more than 15,000 bars back. | No limit. The offset is `na` while its context has fewer than `length` bars, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |
| `ta.sma` | `SeriesSma` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesSma::checked_length` (`src/source/pine_ta_length.cpp`) | Runtime error RE10008 stops the script when the call asks for more than 15,000 bars back. | No limit. The call answers `na` until `length` non-`na` values of its source exist, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |
| `ta.percentile_nearest_rank` | `SeriesPercentileNearestRank` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesPercentileNearestRank::compute` (`src/source/pine_ta_length.cpp`) | Not recorded in this tree. The selectable limit treats this call like the five above. | No limit. The call answers `na` until `length` values have been appended, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |
| `ta.pivothigh`, `ta.pivotlow` | `SeriesPivotHigh` and `SeriesPivotLow` (`include/pineforge/source/pine_ta_length.hpp`), `SeriesWindowExtreme::pivot` (`src/source/pine_ta_length.cpp`) | Not recorded in this tree. The selectable limit counts `leftbars + rightbars` as the bars back. | No limit. The call answers `na` while its context has fewer than `leftbars + rightbars + 1` bars, and the run continues. | `--limit-ta-lookback 15000`, `PINEFORGE_LIMIT_TA_LOOKBACK=15000`, or `pf_ta_lookback_limit_set_checked` with 15000. |

`ta.highest`, `ta.lowest`, `ta.highestbars`, `ta.lowestbars` and the two pivots
run in one class, `SeriesWindowExtreme`
(`include/pineforge/source/pine_ta_length.hpp`).
For the pivots and `ta.percentile_nearest_rank` the tree holds no TradingView
recording at the limit.

With a limit of N bars, a length up to N + 1 is accepted, because it reads N
bars back. A longer length stops the run: the failure code is
`pine_runtime_limit` with the arguments `limit: max_bars_back` and `max: N`,
raised by `max_bars_back_exceeded` (`src/source/pine_ta_length.cpp`). The
length is checked before the call answers, in `series_length`
(`src/source/pine_ta_length.cpp`), so under a limit a longer length stops
the run even on a bar where the default answers `na`. Under a limit a call
site keeps a history bounded by it instead of its whole history
([Memory management](pages/memory-management.md) has the row). A positive
limit is part of the run's continuation hash, and no limit adds nothing to it.

For example, take a call whose length is 15,002 on the fifth bar of a chart
and 2 on every other bar. By default the fifth bar answers `na` and the sixth
bar answers from the last two bars. With a limit of 15,000 the run stops on
the fifth bar. A length of 15,001 reads exactly 15,000 bars back, so it is
accepted under both settings and answers `na` on that short chart.

`run_cap_control` (`tests/test_issue_931_series_lookback.cpp:95`) runs both
settings on `SeriesSma`: under a limit of 15000 a length of 15,002 stops the
run with `pine_runtime_limit`, and with no limit the same length answers
`na`. `run_length_boundary` (`tests/test_issue_931_series_lookback.cpp:20`)
checks the N + 1 boundary on all six classes.

**Selecting the limit.** Every selector sets one number, the most bars back a
series-length window may reach. Zero means no limit and is the initial value
of `current_ta_lookback_limit` (`src/ta_extremes_volume.cpp`). A call
site copies the setting when it is constructed:
`SeriesWindowExtreme::max_lookback_`
(`include/pineforge/source/pine_ta_length.hpp`),
`SeriesPercentileNearestRank::max_lookback_`
(`include/pineforge/source/pine_ta_length.hpp`) and
`SeriesSma::max_lookback_` (`include/pineforge/source/pine_ta_length.hpp`).

| Selector | Kind | What it does |
| --- | --- | --- |
| `--limit-ta-lookback N` (`docker/run_json.py`) | Flag of the JSON runner, `docker/run_json.py` | Limits the lookback to N bars; `0` selects no limit. It wins over every selector below. An empty, negative or non-integer value is a usage error. |
| `PINEFORGE_LIMIT_TA_LOOKBACK` (`docker/run_json.py`) | Environment variable read by the JSON runner | The default of the flag above, with the same values. In the release container set this variable: the entrypoint passes no `--limit-ta-lookback` flag to the runner. |
| `pf_ta_lookback_limit_set_checked` (`include/pineforge/pineforge.h`) | C function of the strategy library | For a host that loads the library itself. It sets the limit of the calling thread: call it before creating the strategy, which copies the limit, then call it with `NULL` to restore the default. `NULL` or 0 selects no limit; a negative value is refused and changes nothing. `PINEFORGE_HAS_TA_LOOKBACK_LIMIT_V1` (`include/pineforge/pineforge.h`) marks a header that declares it. |

A value of 0 from the flag or from `PINEFORGE_LIMIT_TA_LOOKBACK` selects no
limit. When a limit is supplied for a strategy library
that does not export the function, the runner refuses the run and the library
has to be rebuilt against the paired engine.

A host that calls the C function follows this order:

```c
int64_t limit = 15000;                 /* TradingView's value */
char error[256];
if (pf_ta_lookback_limit_set_checked(&limit, error, sizeof error) != PF_SETTINGS_OK) {
    /* refused: error holds the reason and the previous setting stays */
}
/* create the strategy here: it captures the limit of this thread */
pf_ta_lookback_limit_set_checked(NULL, error, sizeof error);   /* this thread: no limit again */
```

The same option is described in the [public contract](pages/public-contract.md),
the [run-failure codes](pages/run-failure-codes.md) and
[Memory management](pages/memory-management.md).

## Verifying the surface yourself

The validation corpus under `corpus/validation/` (312 probes at the pinned corpus commit)
is the engine's own proof that this runtime delivers the surface listed above. It is a
private repository of the maintainers. Whoever may read it runs
`bash scripts/run_corpus.sh` to compile every `generated.cpp`
against `libpineforge.a` and diff each probe's `engine_trades.csv`
against the TradingView export shipped beside it;
`python3 scripts/verify_corpus.py --all` grades the shipped trade lists by
the canonical rubric. `excellent` means that the engine's list of trades is TradingView's
list: every trade with the same side, the same bars, the same prices and the same size,
none missing and none extra, and each profit to half a cent
([Grading profiles and sweep limits](#grading-profiles-and-sweep-limits)). A folder with a
strategy of your own is graded by the same rule: run it on TradingView, export its list of
trades, and put that list beside the one that PineForge writes.

For a trade list from the chart service, `inputs.json` can store the served chart
range and an explicit cut made by the reference producer.

- `tv_served_range_ms` stores the range the chart service supplied. Its
  `from` and `to` are integer Unix milliseconds, with `from` no later
  than `to`. The run includes the whole bar opening at `to` for an
  inclusive range. A trade can enter and
  exit on that bar. A position still open after it has an open row at
  that bar's opening time and closing price, with no exit name. No later
  entry is listed.
- Whoever cuts a reference list records `tv_trades_cut_end_ms` in
  `inputs.json`. This optional integer is a UTC timestamp in Unix
  milliseconds. The list contains only trades that ended strictly before
  that instant. The key works with or without either range.

The requested range comes from `metrics.json` beside the trade list, or
the file named by `tv_metrics_json`. The verifier does not read it. Both
runners read `from` and `to` in `rangeProvenance.requestedRange`,
`wsProvenance.requestedRange` or `range.requested`. A `to` in
milliseconds takes precedence over the top-level date `to`, read at
midnight UTC. The run includes the bar opening at the requested end, or
else at the served end, or else at the latest time in the trade list.
Only `scripts/run_parity_jailed.py` reads `ohlcv_end_ms`, an inclusive
end that replaces these. `ohlcv_start_ms` is inclusive in both runners.

The runner gives the engine the end of a run as
[`series_end_ms`](pages/lifecycle.md). The last chart bar is the one that
opens last at or before it. A script that asks for the last bars alone,
with `calc_bars_count`, gets the last ones that open before it. On a
chart that joins its bars from a finer price file, the last bar is whole,
as on TradingView, so its rows count after the end too, and the runner
hands in the whole file. A declared magnifier on a daily or longer chart
comes with the chart's own bars, and there the rows stop where the last
of these bars ends. With `--runner docker`, `--realtime-tail` or
`--probe-suppress-tail` they stop at the end, and the engine is not told
where that is.

Both runners trade once, from the first loaded bar at or after the
returned start. If none was given, they start on the UTC day of the
served start, or else of the requested start. Without any of these the
run starts at the first loaded bar, which `ohlcv_start_ms` can move.
The first trade of the list never sets the start. Earlier bars cannot
place orders. The same range end applies to marked and unmarked rows.

Without a stored range, the compared trades are those entered from one
feed interval before the first reference entry to the last one. If the
run begins with the price file and enters before the first reference
entry, the runner says so and names the settings that give a start.

Beside a returned start, the requested start only filters the runner's
list. Earlier fills still affect the account. The verifier compares the
entries of both lists from the first matched pair, or from the served
start if that is earlier, and no entry after the served end.

`Trade #` starts at 1 in engine order. `Cumulative PnL` sums the listed
profits in that order. The CSV prints the newest pair first.

Only `tv_trades_cut_end_ms` cuts exits in the verifier. It reports
`cut by the list's own end, n` and the UTC entry and exit times of
each removed row on both sides.

### Grading profiles and sweep limits

There is one rule, with a trailing stop or without. The verifier in this repository,
[`scripts/verify_corpus.py`](../scripts/verify_corpus.py), grades the corpus and any
folder of your own by it, and so does the judge of the sweep behind the
[scoreboard](../README.md#validation-scoreboard).

**A strategy is `excellent` if the engine's list of trades is TradingView's list.** Both are
compared as they are printed, trade by trade, before anything is joined or trimmed:

| What is compared | What `excellent` asks for |
| ---------------- | ------------------------- |
| Trades | none missing, none extra; a trade that stands twice counts twice |
| Side, entry bar, exit bar | the same |
| Entry price, exit price, size | the same number |
| Profit | at most half a cent apart; above about 130,000 the same as a 32-bit number |

- "The same number" is the same decimal number: 1.50 is 1.5. The noise of a floating-point
  number doesn't count: 3085.7400000000002 is 3085.74.
- TradingView prints whole cents, hence the half cent. Its lists show a profit as a 32-bit
  number holds it, and from about 130,000 on such a number has no room for every cent. There
  both profits have to be the same 32-bit number.
- A position with which TradingView's run ends has no exit yet. Its side, entry bar, entry
  price and size count; its closing price, time and profit don't.
- The engine's trades outside the range of TradingView's run aren't compared. The verifier
  says how many there are.
- The numbers of the trades and the order of the rows don't matter.

So a run has to begin and end where TradingView's did. The runner takes both ends from the
stored range above, or from a price file that begins and ends with TradingView's run. If
your prices begin later than that run, its first trades are missing in yours; the verifier
says so and names both dates. A run that goes on behind a position with which TradingView's
list ends closes it later or at another price, and the lists differ; the verifier then names
the bar behind which to cut the file.

One trade that isn't the same takes `excellent` from a strategy. The verifier then says how
many differ and names the first, by TradingView's number of the trade and with both values;
`--show-diffs N` names the first N.

The grades below say how far such a list is from TradingView's. For them the verifier pairs
the entries by time and side, joins the parts of a split trade, trims both lists to their
common window, and counts in steps of the market: a price step is the smallest change of its
price, a quantity step the smallest change of a size. Prices and the P&L are taken at each
strategy's 90th percentile (p90), by sorting the deltas and linearly interpolating at index
`(n - 1) * 0.90`. P&L deltas include rounding, quantity-normalization and exit-drift
adjustments.

A strategy of the corpus takes the steps from its `market.json`. One that
runs on other prices names all three in its `inputs.json` under `runtime_overrides`, as
`mintick`, `pointvalue` and `qty_step`: the run works with them, and the check reads them
there. At the top of the file only the check sees them; the run then goes by its own steps,
and its list can differ. If one is missing, or if a strategy on the corpus's prices names
another step than `market.json`, the check stops and names the strategy.

A folder of your own names its steps in the same way. In a corpus without that file, and
in a folder outside a corpus, a step can be missing. `excellent` doesn't need it; the grades
below are then judged in percent, and the result says so.

`parity_profile` in `inputs.json`, `strict` or `production`, is a name only now: the rule is
the same for both. Up to 2.0.2 prices and the P&L had to keep a limit at the 90th percentile
only, in nine trades out of ten: from 2.0.0 on half a price step and what it is worth, up to
1.16.0 0.01% of the price and 1% of the profit for every market, with 0.02% for the exits of
`production`, the profile of a strategy with a trailing stop.

308 strategies of the corpus are among the sweep's probes, too.

No probe is excused from its grade. One,
`corpus/validation/anomaly-equity-mirror-strategy-equity-01`, still carries
`expected_tier: anomaly` in its `inputs.json`; the verifier no longer reads that
word. Our list of its trades is TradingView's, and it grades `excellent` like the
others.

`verify_corpus.py` ends with 0 when no strategy is below `strong`. A release asks for
more: `scripts/check_corpus_parity.sh` fails as soon as one isn't `excellent`.

The benchmark under [benchmarks/](../benchmarks/) grades PineForge, [PyneCore](https://github.com/PyneSys/pynecore)
and vectorbt with the verifier's rubric; [PineTS](https://github.com/LuxAlgo/PineTS)
runs indicators only. In our own private tests, 100 strategies with both told TradingView's first
bar and the market's smallest quantity, PineForge 2.0.0 grades 100 excellent and PyneCore 6.18.1
98.
