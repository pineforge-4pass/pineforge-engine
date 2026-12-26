# ABI v4 Live Surface {#live_surface}

@tableofcontents

**ABI v4** was the version that appended 24 of the 25 exports below and two
`pf_report_t` fields for a host that runs a strategy live by recomputing
`run_backtest_full` over its accumulated bars. They were written for the earlier
Python `pineforge-live` runtime, which is retired; the native runner in `runner/`
replaces it. ABI v4 shipped in v1.0.0, `strategy_initial_capital` in 1.8.0; v0.13.1, the last 0.x release, had ABI 3.
The current `PF_ABI_VERSION` is 10. Rebuild strategy libraries and
include `entry_commission` at the end of each `pf_trade_t` mirror. Every one
of the 25 symbols is
**default off / read-only** and **never changes a historical run**: the
four configuration setters below default to the pre-v4 behavior, and every
accessor is a pure read over state the engine already computed for its own
internal use. Historical identity is pinned on synthetic tapes by the CTest row
`test_live_flags_off_identity` (every flag toggled on then off, and an idle
abort, leave the trades unchanged), and was measured over the corpus when the
surface landed ([Evidence](#live_surface_evidence)).
<!-- expectation corrected: 7 -> 8, because the old host-sized intent is rejected. -->

**No new evaluator in this surface.** A recomputing host calls
`run_backtest_full` again. The optional native C++ runner in this engine repository
uses `strategy_stream_*` instead (see @ref streaming and `runner/README.md`).
Its live extension API, journals and verification scope are separate from
these recomputation controls.

## The 25 symbols

| Symbol | Purpose | Default | Changes history when off? |
| --- | --- | --- | --- |
| `strategy_request_abort` | Set a cooperative abort flag, consumed by the run in progress, checked at the top of the batch run's ordinary and aggregated paths. | N/A — an action, not configuration; cleared at `run()` entry. | No |
| `strategy_last_run_status` | `0` completed, `1` `NOT_COMPLETED` (failed, aborted, or void setter failure outside a run or stream), `-1` if `s` is `NULL`. A zero status alone does not establish success; read `strategy_get_last_error` and `strategy_get_last_error_code` after every setter and every start. | N/A — read-only. | No |
| `strategy_set_realtime_tail` | Mark the array's last bar as a still-forming tail (§3.1 semantics below). | Off (`on == 0`). | No |
| `strategy_set_probe_suppress_tail_logic` | Skip the ordinary script calculation on the last script bar. The broker still matches orders and the adapter still runs its close checks, including any margin call due on that bar (§3.2 below). | Off (`on == 0`). | No |
| `strategy_set_path_order` | Force the intrabar leg order used by every OHLC-path helper (§3.3 below). | `0` AUTO (the unchanged TV-emulator "nearer-to-open" rule). | No |
| `strategy_last_bar_dual_entry_path` | Read which side won a same-bar dual-entry-stop arbitration on the last dispatched bar (`0` none, `1` long-first, `2` short-first, `-1` if `s` is `NULL`). | N/A — read-only per-bar snapshot. | No |
| `strategy_set_broker_state_hash_recording` | Toggle a 64-bit broker-state hash appended to `pf_report_t::broker_state_hash` after each report point (§3.4 below). A bare native host gets points under `KernelRecorded`. | Off (`on == 0`); `broker_state_hash` stays `NULL`/0-length. | No |
| `strategy_broker_state_hash` | The final broker-state hash of the most recent `run()`, whether or not recording was on. `0` if `s` is `NULL`. | N/A — read-only. | No |
| `strategy_pending_orders_len` | Count of pending rows. Each exit on a lot has one row, even with two working prices. `0` if `s` is `NULL`. | N/A — read-only. | No |
| `strategy_pending_order_get` | Copy the *i*-th row into a `pf_pending_order_v1_t` snapshot (see [The pending-order mirror](#live_surface_pending_mirror)). | N/A — read-only. | No |
| `strategy_pending_order_layout` | The field table (`pf_field_desc_t[]`: name, type, offset, size) of `pf_pending_order_v1_t` as this runtime compiled it. Static storage, no handle needed. | N/A — static. | No |
| `strategy_pending_order_fill_qty` | `qty` is the number of contracts that the *i*-th resting order opens when it fills, as of the read ([how it is counted](#live_surface_pending_mirror)); a later call, cancellation or fill can change it. The price handed in changes nothing. The call also returns the sizing rule (`EXPLICIT` 0, `FROZEN_PLACEMENT` 1, or `AT_FILL` 3) and a `close_only` flag. A default size in percent of equity or in cash reports 1, with the units it gave at the call. `DEFAULT_STOP_PLACEMENT` (2) is reserved for ABI compatibility; the native engine never writes it. Returns `0` on success; `1` — with `qty` NaN, `close_only` 0, `partition` -1 — when the order is an exit, a close or a margin call (its fill qty is decided against the live position at the fill); `-1` with nothing written when `s` is `NULL`, `index` is out of range, or any out-pointer is `NULL`. | N/A — read-only. | No |
| `strategy_pending_order_level_resolved` | `1` when the *i*-th order's `from_entry`-relative offsets resolve now (entries/plain orders/empty-`from_entry` exits: always; a bound exit: only once that entry has filled in the current cycle). `-1` if `s` is `NULL` or `index` is out of range. | N/A — read-only. | No |
| `strategy_pending_order_effective_levels` | The *i*-th order's resolved `stop`/`limit`/`trail_activation` price levels, as the fill path resolves them. `NaN` for an unset/unresolvable leg. Returns `0`; `-1` with nothing written under the same three conditions as `strategy_pending_order_fill_qty` (`s` `NULL`, `index` out of range, or any out-pointer `NULL`). | N/A — read-only. | No |
| `strategy_trail_best_price` | The best price since the position was opened, its opening fill included: the highest for a long, the lowest for a short. It is the position's and needs no trail; an exit trail counts its own best price from its own start. `NaN` if `s` is `NULL` or no position is open. | N/A — read-only. | No |
| `strategy_position_avg_price` | The live position's volume-weighted average entry price. `NaN` if `s` is `NULL` or the position is flat. | N/A — read-only. | No |
| `strategy_position_cycle_seq` | The live position's cycle id: `0` when flat, a fresh nonzero id per open/reversal, unchanged across same-direction adds. `-1` if `s` is `NULL`. | N/A — read-only. | No |
| `strategy_closed_trade_entry_id` | The entry id of the *i*-th REPORT-row closed trade (same row space as `strategy_closed_trade_entry_incarnation`: `trades_` then the range-end rows). `NULL` on a `NULL` `s` or out-of-range index. | N/A — read-only. | No |
| `strategy_closed_trade_exit_id` | The exit name shown in the trade list (see [String lifetimes and id conventions](#live_surface_strings)). | N/A — read-only. | No |
| `strategy_closed_trade_exit_comment` | The exit comment string, same row space and lifetime as `strategy_closed_trade_entry_id`. | N/A — read-only. | No |
| `strategy_closed_trade_close_cause` | Why the *i*-th trade exited: `0` UNKNOWN (reserved for a valid trade with no cause; no live derivation currently returns it), `1` SCRIPT, `2` BRACKET, `3` MARGIN_CALL, `4` INTRADAY_LOSS_CAP, `5` INTRADAY_FILL_CAP, `6` RANGE_END (always wins). `-1` if `s` is `NULL` or `trade_index` is out of range, matching every other indexed accessor's bad-index convention. | N/A — read-only. | No |
| `strategy_position_size` | The script-facing signed position size (`strategy.position_size`; while a same-bar `process_orders_on_close` close is frozen it reads the pre-close position). `NaN` if `s` is `NULL`. | N/A — read-only. | No |
| `strategy_initial_capital` | The engine's effective configured initial capital after the native run specification or strategy override. `NaN` if `s` is `NULL` or the read raises. | N/A — read-only. | No |
| `strategy_current_equity` | `initial_capital + netprofit` — **not** Pine's `strategy.equity`, which also adds open profit. `NaN` if `s` is `NULL`. | N/A — read-only. | No |
| `strategy_script_bars_processed` | Total script bars dispatched by the most recent `run()`, mirroring `pf_report_t::script_bars_processed`; includes a stream's warmup leg plus every realtime tick-driven bar. `-1` if `s` is `NULL`. | N/A — read-only. | No |

## Flag semantics

The four semantics below keep the numbering (§3.1–§3.4) of the retired Python runtime's design they were written for;
see `include/pineforge/pineforge.h` for the full doxygen (dispatch-path
scope caveats, interaction with `calc_on_order_fills` and the bar
magnifier, etc.) — the header is this repository's source of truth.

### §3.1 — `strategy_set_realtime_tail(s, on, horizon_bars)`

The last bar of the array fed to every subsequent `run()` is a still-forming
tail, not the chart's rightmost historical bar. This is **persistent
configuration**, not one-shot: it stays in effect until a caller passes
`on == 0`. When `on` is non-zero:

1. In a chart callback `barstate.islast` is true exactly when `bar_index == last_bar_index`. A horizon beyond the supplied script bars therefore makes it false on the forming bar. In a stream it is false on every warmup bar, because another bar follows, and true on every new one.
2. The session flags do not read this setting. All of them go by the trading day of the bar.
   `session.isfirstbar` is the first bar that came. `session.islastbar` is the bar that ends with
   the day's trading, on a chart with early (pre-market) and late (post-market) bars with its late
   trading. A day that brings no bar there has none. A comma in the hours begins a session of its own
   with a first and a last bar, and a `U` goes on with the same one. What trades on a day off has a
   session of its own, too. Where the grid cuts the first bar of a session, as with bars of an hour from
   09:00 on and an opening at 09:30, the next one is a first bar as well, and if that one ends the session,
   both are last bars. All of this is recorded on TradingView. A day of the daily limits begins with each
   first bar.

   A list of days (`session_corrections`, `session_holidays` or a trading calendar) says when the days
   end that it names, and the usual hours say it of all others. So as soon as one day is named, a day
   that stops trading ahead of its end has no last bar, over history as in a live run. The run says so
   once if the script reads the flag: `days_without_last_bar` (@ref report_schema).

   Where no day is named, a run over history goes by its bars on a chart of the regular hours alone:
   the last one of each day is its last bar. A live run knows no later bar yet and goes by the hours.
   The same holds for trading on a listed day off, whose end no list gives. On a market that never
   closes the hours decide in any case, as recorded on TradingView: a date there that falls silent
   before its end has no last bar. A requested day ends on schedule, too, as recorded: one that stops
   trading ahead of the end of its hours has neither flag, unless a list gives that end.

   `session.islastbar_regular` keeps to the regular hours by the same rule: those of the run, or its
   `regular_hours` where the kind is `extended`. Where no day is named it is on the last regular bar of
   every day, also with early and late bars.

   Some markets trade once more at the very close, and the file can have a bar of its own for that print.
   It takes both flags from the bar before it, as recorded on TradingView for a share in Tokyo. A bar that
   stands alone behind the print, later than one bar of the file, has neither (@ref mtf). Over
   history the next bar tells the run that it comes. A live run waits for it once at least half of the days
   before, and three of them, have had one, also where a bar stood alone behind it. Until then the bar that
   reaches the close has the flags. So without a warmup the first days of a live run differ there from its
   own backtest. If your feed sends such prints, set `closing_prints` (@ref streaming), and the run waits
   from its first day on. Round the clock only a day in front of a pause can have one, such as a Friday, and
   only these days are counted. On a day with early bars, and on a chart with early and late bars, the print
   is a late bar like any other.

   A chart has early and late bars when the host sets its `session_kind` to `extended`. If no bar of
   twenty days or more opens outside the regular hours then, the run says so:
   `no_bars_outside_regular_hours` (@ref report_schema). On any other chart the bars can show them where
   the hours of such trading are known: of a share in New York, hours of `0930-1600` in
   `America/New_York`, or where the host names `extended_hours`. There a day shows them by a bar ahead of
   the opening, or by one that opens an hour or more behind the close, and one such day in twenty is
   enough. So a bar ahead of 9:30 shows extended hours in New York. Nearer to the close an odd print looks
   the same. The run looks at all days before and at least at the first thirty of its history. A live run
   with fewer days in its warmup knows less than its own backtest, and on those days the two can differ.
   So can two backtests over a file that grows: while it has fewer than thirty days, another day in it can
   change these flags on the days before. Set `session_kind` and `extended_hours`, and nothing is left to
   the bars.

   Early and late bars run from the start to the end of the `extended_hours`. Where nobody names these they
   run from 04:00 to 20:00 local time, and beyond that as far as two days have shown. If the bars alone show
   them, and at least half of the days and three of them have ended at one and the same time, late trading
   ends there. With the kind `extended` and no `extended_hours`, `session` can also hold the whole day. Then
   the day ends with it: if other `regular_hours` stand beside it, or, but for a share in New York, if none
   of these days has such a bar beside it. On a short day that is named late trading ends as much sooner:
   with `0930-1600` and `0400-2000` a day that closes at 13:00 ends at 17:00. If `extended_hours` have dates
   in them, they say it of each date themselves. A short day that nobody has named has no last bar on such
   a chart.

   On a chart without early and late bars each bar beside the hours only makes its date longer. Over
   history that date ends with its last bar. A live run has no later bar yet. It takes the close for the
   end, until at least half of the days before, and three of them, have ended at one and the same later
   time. The late trading of a share in New York is known. So a bar behind its close is an odd one as long
   as the days before haven't ended there: the day ends with its hours, live as over history. An evening
   alone on a day off has its first bar, and over history its last one. In a live run list all days off in
   `session_holidays`: without that one the run stops at the missing hours. A request reads the facts and the
   bars of its own symbol. Hours past midnight or around the clock have no early and no late bars.
3. The flag leaves `bar_index` alone. For `last_bar_index`, Pine adds `bar_index_offset` to `horizon_bars - 1` when the horizon is positive, or to the expected last script index otherwise. Where the script asks for the chart's last bars alone, the bars before them come off either number.
   With a positive horizon, `last_bar_time` is exact when the horizon bar is in the
   script-bar array, one script-TF step per missing bar past the array's last bar
   otherwise, leaving out closed hours and dates listed as off; under aggregation
   (`input_tf < script_tf`) it is extrapolated from the first bar instead.
4. The range-end synthetic close row/trade is skipped (no `open_at_end`
   row). Each point shows equity right after that bar's last fill at its
   price, or at the close if there was no fill. Both account extremes
   keep the prices and lot changes seen during execution.
5. The tail flag leaves the kernel's session close facts for interior bars unchanged.

Every run evaluates the session flags, also on the aggregated and magnified batch paths. A single
bar without a timeframe has no known end: neither last-bar flag is set on it. With no dated override and
a horizon beyond the six script bars, a tape from one regular session ending at its scheduled close gives:

| path | `session.ismarket` | `session.islastbar` | `barstate.islast` |
|---|---|---|---|
| `run(bars, n)` | `111111` | `000001` | `000000` |
| `run(1, 1)` chart timeframe | `111111` | `000001` | `000000` |
| `run(1, 5)` aggregation | `111111` | `000001` | `000000` |
| `run(1, 5)` aggregation, magnifier | `111111` | `000001` | `000000` |

To supply a dated Pine chart calendar before the run:

- C++ hosts call `PineStrategyHost::set_symbol_calendar` with ascending,
  nonoverlapping `(open_ms, close_ms)` pairs in epoch milliseconds.
- C hosts call `strategy_set_syminfo_metadata` with `symbol_calendar_days`
  set to the number of days, and `symbol_calendar_open:<i>` and
  `symbol_calendar_close:<i>` set to each day's endpoints in epoch milliseconds.
  Index from `0` and supply all days in ascending, nonoverlapping order.
  The Pine host installs the calendar when the run begins.
- With `scripts/run_strategy.py`, use `--runner ctypes` and point
  `PINEFORGE_RUN_SESSION_CALENDAR` at a `pineforge-symbol-calendar/v1` JSON file.
  Its `sessions` array holds the same pairs.
  Optionally set `PINEFORGE_RUN_SESSION_CALENDAR_SHA256` to the file's SHA-256 digest.

Whichever way you take, begin the calendar a year before the run's first bar, with every
trading day and no day off in it (@ref timeframes).

For example, on a regular 15-minute chart with `0930-1600:23456` in UTC,
both flags are false on a forming 12:45 bar on 2025-01-02 without an
override. Both are true on the same bars if that day's supplied interval
is 09:30 to 13:00 UTC. The override also applies to covered regular
intraday bars in historical runs. In a live run no bar is missing where the
list has no day, and a bar of the chart that the run joins from shorter ones
is calculated at a listed day's close if nothing more trades in it. The list
does not add dated intervals to `NativeRunSpec` or add missing bars. Nor does
it move the times of the chart's bars: a day that opens
at another time needs its hours in `session_corrections` as well
(@ref timeframes).

With the tail flag off (`on == 0`, the default), the run keeps the ordinary
historical batch semantics.

### §3.2 — `strategy_set_probe_suppress_tail_logic(s, on)`

On the last script bar of each subsequent `run()`, the host skips the ordinary
`on_bar` call and the orders it would place. With `calc_on_order_fills`, an
eligible fill can still run the script on that bar. What the *broker*
owes that bar it still does: the kernel still matches a resting liquidation
on the bar's path, and the adapter still runs its post-script close pass
(`on_bar_close`) whether or not the script ran. A margin call or an
intraday-cap close that
comes due against the forming bar is therefore **booked on that bar**, not
deferred to the next non-suppressed run. Measured on two bars of a short
position whose second bar liquidates: with the flag on, the host is called once
(bar 0 only) and the closed-trade row is still
`Margin call @105.0000 qty=3.809524 t=2000` — the same row, at the same
timestamp, as on the same bars with the flag off. That row is the kernel's
path liquidation; the close pass books its own: a carried 9.5 @ 100 short
with a 0.1 % fee whose tail bar reaches 105 books the adapter's margin call
1.7504761904761923 @ 105 at the post-script checkpoint, flag on or off
(the private test `test_adapter_margin_schedule_differential`).

So a caller that polls a forming bar sees the liquidation that the broker has
already decided, not a report that comes one run late.

Resting orders can fill on the forming bar; the post-run pending-order
book shows which orders are still resting after fills and close checks. The
report has the rows of a position that is still open, on every chart.
This is persistent configuration, like `strategy_set_realtime_tail`, and
**independent of it** — the two flags are not coupled; set each explicitly.

Dispatch-path scope, measured on a ten-bar 1m tape (and a 17-bar one for
the aggregation row), counting the host calls with the flag off and on:

| path | calls off | calls on | what the flag does |
|---|---|---|---|
| `run(bars, n)` / `run(1, 1)` | 10 | 9 | the last bar is not calculated |
| `run(1, 1)` + bar magnifier | 10 | 9 | honoured, not a no-op |
| `run(1, 5)` aggregation | 3 | 2 | the last **complete** bucket is not calculated |
| `run(1, 1)` + `calc_on_order_fills` | 11 | 10 | see below |

Two of these contradict what this paragraph used to claim. The bar
magnifier is **not** a silent no-op: the probe is honoured there exactly as
on `dispatch_bar`. And `calc_on_order_fills` is not a no-op either, but it
is not a full suppression: the tail bar's *ordinary* calculation is
suppressed, while an eligible fill on the tail bar still recalculates the
script. With the flag off, bar 9 is calculated twice (once ordinarily, once
for the fill); with it on, bar 9 is calculated once, and that one call has
`barstate.islast` set — it is the fill recalculation.

In the 1-minute to 5-minute example above, the trailing partial bucket is
not calculated with either flag setting, as on every timeframe
([The last chart bar](@ref lifecycle_historical_calendar_tail)). On
17 1-minute bars aggregated to 5 minutes, the host sees the buckets opening
at +0, +5 and +10 minutes with the flag off, and +0 and +5 with it on. The
bucket opening at +15, which holds only two of its five inputs, appears on
neither.

On a Pine handle, both historical overrides must be off before calling
`strategy_stream_begin`. Clear them with `strategy_set_realtime_tail(s, 0, 0)`
and `strategy_set_probe_suppress_tail_logic(s, 0)`. If either flag is set,
stream begin refuses with `native stream cannot use historical probe/tail overrides`.

A one-bar array is all tail, so `run(bars, 1)` skips its only ordinary script call.

Under `process_orders_on_close`, a carried position's margin checkpoints are
not skipped on the suppressed last bar: the bar-open slice, the kernel's path
liquidation and the adapter's post-script close pass all run there, as on any
settled bar (see
the private test `test_adapter_margin_schedule_differential`). Only the ordinary
script calculation is suppressed.

Default off (`on == 0`): every historical run stays byte-identical to
before this flag existed.

### §3.3 — `strategy_set_path_order(s, mode)`

Forces the intrabar leg order every modeled OHLC path the engine walks uses
(stop/limit fill priority, exit trail walking, dual-entry-stop arbitration,
bar-magnifier sub-bar sampling, and the excursion columns a source host
reports on a closed row), until a caller sets a different mode:

- `0` **AUTO** (default) — the unchanged TV-emulator rule: the leg nearer
  `open` (by `|high-open|` vs `|open-low|`) goes first.
- `1` **HIGH_FIRST** — force `O → H → L → C` regardless of the bar's own
  shape.
- `2` **LOW_FIRST** — force `O → L → H → C` regardless of the bar's own
  shape.

Any other `mode` records a typed `setting_rejected` error through
`strategy_get_last_error` and `strategy_get_last_error_code`. A live probe runs
the **same** forming bar under both forced orders and emits only the fills that agree between
the two — a fill that depends on which leg TradingView's own (unobservable,
still-forming) bar will resolve to is path-dependent and must be suppressed
rather than guessed. Persistent configuration, like
`strategy_set_realtime_tail`.

The mode is carried by the **run**, in `NativeRunSpec::path_order`: a
native-bound source host projects this setting into that field at begin —
at `run()` and at `strategy_stream_begin` alike — and a bare native host
declares the field itself; every modeled path the native driver walks then
resolves its leg order from that field. So the setting takes effect at the
next begin rather than mid-run, and a stream is **not** exempt: a confirmed
bar pushed with `strategy_stream_push_bar` is sealed on the same forced
waypoint sequence a `run()` walks (measured on a 99/101 bracket and an
AUTO-low-first touch bar: both routes exit at 99.00 under AUTO and at
101.00 under HIGH_FIRST). What a forced order cannot reach is an observed
tick (`strategy_stream_push_tick`): one price is not a modeled path and has
no legs to order, so the same tape fills identically under all three modes;
the forming bar those ticks build is ordered only when it seals, on the
waypoint sequence above.

Default AUTO (`mode == 0`): every historical run stays byte-identical to
before this flag existed.

### §3.4 — `strategy_set_broker_state_hash_recording(s, on)`

When `on` is non-zero, every subsequent report point appends
`strategy_broker_state_hash`'s value to `pf_report_t::broker_state_hash`.
For a bare native host, report points come from
`NativeReportPolicy::KernelRecorded`; a host using `HostRecorded` must append
its own report rows and does not get kernel rows. On a completed run the
recorded length matches the number of report points, and under
`KernelRecorded` it matches `pf_report_t::script_bars_processed`. A Failed or
Aborted run can expose a shorter prefix, whose last row need not equal the
final scalar. Cleared (the recorded array emptied, not the flag) at the start
of every `run()`; the flag is persistent configuration, like
`strategy_set_realtime_tail`. Also covers a stream's warmup `run()` and every
report point the realtime tick stream dispatches afterward — set this
**before** `strategy_stream_begin` to also record the warmup leg.

Default off (`on == 0`): `pf_report_t::broker_state_hash` is `NULL`/
0-length and every historical run stays byte-identical to before this flag
existed.

## Abort semantics (§3.5)

`strategy_request_abort(s)` sets an atomic flag from any thread, consumed
by the run in progress and cleared at `run()` entry (a no-op when idle),
checked at the top of every batch path and stream input loop. A request that comes while the script calculates counts behind that calculation: what it closes at once and what it orders for its own close still trade.
`strategy_last_run_status(s)` (an append-only status accessor) reports
whether the handle is complete (`0`) or `NOT_COMPLETED` (`1`, for a failed
or aborted run, or a void setter failure outside a run or stream); `-1` if `s` is `NULL`. A zero
status alone does not establish success, so read `strategy_get_last_error`
and `strategy_get_last_error_code` after every setter and every start. The CTest row `test_live_flags_off_identity` pins
**"abort before run → run completes"**: requesting an abort before a run
starts must not prevent that run from completing, since the flag is
cleared fresh at `run()` entry.

## String lifetimes and id conventions {#live_surface_strings}

`strategy_closed_trade_entry_id` / `_exit_id` / `_exit_comment` return
pointers valid **until the next run or stream begins on this handle**, or the
handle is freed. Further reads and stream calls leave them valid. `NULL` on a `NULL`
handle or an out-of-range trade index.

`strategy_closed_trade_exit_id` returns the exit name shown in the trade list:

- a real `strategy.exit` bracket leg — the user's own id, unchanged.
- a named `strategy.close(id, ...)` — `"Close entry(s) order " + id`.
- `strategy.close_all()` or an empty target — `"Close position order"`.
- a margin call — `"Close position order"`, with the exit comment `"Margin call"`.
- a close by a risk limit or the daily filled order limit — its reason, for
  example `"Close Position (Max Drawdown)"`.

If a script's close, a risk limit or the daily filled order limit opens a lot on the
other side, `strategy_closed_trade_entry_id` returns that close's displayed name for it.

A caller matching exit ids back to its own `strategy.close` calls should
compare with `"Close entry(s) order " + id`. Versions before 2.0.0 returned
`"__close__" + id` for a named close, `"__pine_close_all"` for a position close
(`"__close__"` where a C++ host called `strategy_close_all()` itself),
`"__margin_call__"` for a margin call and `""` for the drawdown, daily loss and
order limits. From 2.0.0 on, `"__close__"` is only an internal label.

`pf_pending_order_v1_t` string fields (`id`, `from_entry`, `oca_name`,
`comment`) are copied into fixed `char[64]` (`PF_PENDING_ORDER_STR_CAP`)
NUL-terminated buffers inside the snapshot itself — no separate lifetime to
track — with a `*_truncated` flag and a `*_hash64` (FNV-1a 64 of the full
source string) for the rare id longer than 63 bytes.

## The report array

ABI v4 appends two fields to `pf_report_t`, directly after
`equity_curve_len` (append-only, per the struct's stability guarantee):

```c
uint64_t* broker_state_hash;      /* per-report-point hash, ABI v4 */
int64_t   broker_state_hash_len;  /* length of broker_state_hash */
```

`NULL` / 0-length when `strategy_set_broker_state_hash_recording` was off
(the default), no report points were recorded, or a bare host kept
`HostRecorded`. When populated on a completed `KernelRecorded` run,
`broker_state_hash_len == script_bars_processed` and the last element equals
`strategy_broker_state_hash`'s value at the end of the run. A Failed or
Aborted run can have a shorter prefix. Heap array, freed by `report_free` —
same ownership rule as `trades` / `equity_curve` / `trace`.

## The pending-order mirror {#live_surface_pending_mirror}

`strategy_pending_order_get`, `strategy_pending_order_fill_qty`,
`strategy_pending_order_level_resolved` and `strategy_pending_order_effective_levels`
use the same zero-based row index. The C++ host counts and lists the same rows.
An exit waiting for an entry has one row. Once attached, it has one row per
covered lot, even when several lots share an entry ID. Its limit and stop
appear together, or in a row each when a group has left them different units.
A trailing stop shares the stop's place; the effective levels
include the trail activation price when known.
A program can read the rows in the notice of a fill, too. An order that has yet
to trade at that price still has its row there, at its place in the queue.
If the fill has reached a risk limit, the limit's close has a row behind them.
Its `qty` is `NaN`: the account makes the close behind the last order of that
price, for all that is held by then, and makes none if nothing is.

For an exit, `quantity_intent_*` records the requested units, fraction or
whole lot; `requested_partial` describes the request and
`quantity_reservation_present` stays zero.
Once attached, `qty` shows the units granted to the first surviving price
(limit before stop), which also supplies the comment and cancel group.
When `legs_definition_value_present` is one, `legs_definition_*` shows the
exit's original limit, stop, trail start and tick distances, with `NaN` for
missing terms, even when the working prices change.

For a default-sized entry or plain order, `qty` gives the working units.
`frozen_default_qty` gives the units bought by the cash or equity budget
before any reversal, or `NaN` for fixed or explicit units. If the account
could only afford the closing leg, `affordability_close_only` is 1 and
`qty` gives the units of that leg.
`market_admission_observation_requested_quantity` gives the units that the
call asked for, before any cut.
`pine_frozen_market_instruction_transaction_units` gives the full market
transaction, including units that close the other side.

`created_bar`, `created_position_side`, `sizing_equity` and `sizing_mark`
describe the last call the order took. A refused amendment leaves those
facts in place. `sizing_price` and `default_stop_sizing_price` give the
price that call used to convert cash or a share of equity to units.
For a size in units they give the call's mark.
`sizing_fx` is `NaN` if the placement rate is unavailable. `tv_carry_qty`
gives the held units carried into that call, also during the calculation that
sends it.

`incarnation` identifies the order even when it moves in the queue, and
`birth_bar` and `birth_cause` identify the script call that placed it.
A call made in a calculation that a fill has set off reads `ChartEvaluation` too.
The old queue priority (`created_seq`), replacement history, fill cursor and
recalculation details read as zero or their empty value (`-1` or `NaN` where
applicable). The same applies to the old admission and sizing reviews, paired
orders (`short_seed_collision_role` among them), reservation changes, dormant
brackets and exit leg history.

`pf_pending_order_v1_t` is a frozen, C-compatible POD layout described by
`strategy_pending_order_layout()`. `PendingIntentView` reads the standing
orders through `OrderLink::pending_orders` without allocating.
It starts with `struct_version` and `size` (a self-describing header), followed
by 404 public projection fields (`PF_PENDING_ORDER_FIELD_COUNT`, 406, counts the
header too) (scalars by value, strings
as the fixed `char[64]` + truncated-flag + hash64 triple above, enums as
`int32_t`). `strategy_pending_order_get(s, index, out, size_in)` copies
`min(size_in, sizeof(pf_pending_order_v1_t))` bytes: an older reader with a
smaller struct gets a valid prefix; a newer reader must not read past
`pf_pending_order_v1_t::size`. Returns `0` on success; `-1` with nothing
written when `s`/`out` is `NULL`, `index` is out of range, or
`size_in < 8` (too small for even the header). The layout is
self-described by `strategy_pending_order_layout`, so an FFI consumer
builds its struct from that table instead of a hand-typed copy —
the mirror can grow (append-only) without breaking it.

`strategy_pending_order_fill_qty` reports what an entry or a plain order opens
when it fills, as of the read: its units less those that cover the other side.
A market order covers the position that it meets at its turn. The buys trade
first, then the sells, each side in the order of the queue, and a waiting market
close takes its turn among them. An order with a limit or a stop price covers
the position after the market calls already made on this bar. `close_only` is 1
when nothing is left to open. An order in an OCA group is reported alike. The
function's comment in `include/pineforge/pineforge.h` gives examples.

The report is made before the fill, so the fill can differ: where it is checked
against equity, price or margin (for example, an entry the account cannot afford
in whole units), where a margin call or the close of a risk limit comes in
between, and where an order or an exit with a price trades before this one.

## Evidence {#live_surface_evidence}

Three measurement scripts showed, when the surface landed in September 2026, that
the ABI v4 surface changes nothing about a
historical run when its flags are left at their defaults, and that the
engine's own bar aggregation agrees with the corpus's graded feed. They are
not CI gates; re-run them to hold the claim on a later tree:

| Check | Script | Result |
| --- | --- | --- |
| Flags off | `scripts/live_flags_off_identity.py` | 312 corpus strategies, 0 differ from the build before the surface. The reference was built from a separate checkout, as the script describes (`--root`/`--emit`/`--reference`), not taken from the committed corpus CSVs, which can be older. |
| Live flags on | `scripts/live_flags_lane.py` | 312 strategies, 0 react to the flags. 130 trades still open at the end were taken out before the trades were compared, because the harness alone reports them. |
| Bars built here | `scripts/bar_identity_lane.py` | 222,295 bars compared (engine `aggregate(1m)` with the graded 15m feed); 2 explained differences in the open (leading rows without volume); 0 unexplained across open/high/low/close/volume/missing. |

All three are read-only: none writes to the `corpus/` submodule or changes
a build target. Run them from a clean tree with the corpus strategy
libraries already built (`SKIP_RUN=1 SKIP_VERIFY=1 JOBS=8
scripts/run_corpus.sh`); see each script's own `--help` / module docstring
for flags.

@see @ref streaming for the `strategy_stream_*` lifecycle used by the native
`pineforge-live` runner.
