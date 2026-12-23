# Historical to realtime streaming {#streaming}

@tableofcontents

Use the streaming lifecycle when a strategy must warm on confirmed OHLCV and
then continue on normalized ordered trades **without replacing its instance**.
The handoff preserves broker state, position and equity, pending orders, Pine
series and variables, TA objects, `request.security()` evaluators, and a
partially formed higher-timeframe candle.

Stream begin fails when script preparation throws, for both standard and unknown
C++ exceptions. It returns failure, exposes the preparation message through
#strategy_get_last_error, and reports NOT_COMPLETED through
#strategy_last_run_status; no warmup or realtime computation starts. A thrown
legacy setter likewise permanently refuses later begins on that handle. An
already-active stream keeps its begin-time settings until it ends.
After a failed stream begin, recreate the strategy handle before starting again.

The optional **native C++ `pineforge-live` executable** in this repository
uses this lifecycle directly. It includes native normalized-feed transport,
SQLite recovery and order-action webhooks; see the
[native runner guide](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md).
Webhooks are optional: use `--webhook-routes` for per-action routing or read
committed actions with `pineforge-live actions --ledger L --after 0 --follow`.
Delivery timing and receiver errors never influence computation.

A host can instead recompute `run_backtest_full` over its accumulated bars
with the [ABI v4 live surface](@ref live_surface); the earlier Python runtime
that did so is retired. Tick-stream fills at observed
prices/times can differ from batch OHLC path assumptions.

## Backtest vs live {#backtest_vs_live}

Backtest and live are modes of one engine. Confirmed-bar streams use the same
modeled OHLC and Pine order policies as backtests; only genuine observed trades
use tick prices instead of the historical OHLC path. The following historical
look-ahead information is unavailable to a continuing live run:

- A historical opening script-bar seed can contain the complete script candle's
  high and low. Live aggregation has only the children received so far and cannot
  include later children; sibling-stop ordering still applies to the confirmed
  policy bar already supplied, without projecting those future children.
- Historical `request.security(..., lookahead_on)` can project a requested
  period's final OHLC before that period closes. Live publishes only information
  that has arrived, not the future period close.
- Historical next-source-bar lookup can inspect a retained future candle.
  Live has no such candle; requested-context feeding also cannot inspect the
  next actual input timestamp before that input arrives.
- A one-bar historical run can accept an undetected timeframe. Live startup
  needs explicit timeframe metadata or enough confirmed timestamps to infer
  cadence; both the adapter fallback and startup validation have this limit.
- History knows the final retained source-bar index. A continuing warmup cannot
  know that eventual index, while realtime `barstate.islast` describes the latest
  available bar rather than hindsight's final bar.
- Historical EOF can seal the final run/session boundary. Live needs an explicit
  end event or a known calendar boundary; provisional last-regular-session-bar
  facts cannot assume an unseen next bar or session closure.

These look-ahead differences are deliberate, like TradingView history versus
realtime. They are not emulated by supplying future data to live execution.
Batch also tolerates gappy historical exports, but a stream refuses a missing
confirmed bar: the feed adapter must recover it from REST or stop, never invent
a candle. Where nothing traded there is no bar to recover: the adapter calls
#strategy_stream_advance_time before it pushes the next bar. Pine streams refuse
`calc_on_order_fills` because a fill cannot trigger a script calculation. With `calc_on_every_history_tick` the warmup has
history ticks, as in batch, and the live bars have none.

A requested period ends on its last bar by the hours of the market and by the
run's list of days off and short days, in batch and in a confirmed stream alike.
Only a requested bar that opens in a break and ends at the extended close before
it (@ref mtf) comes earlier in batch. A stream shows it after the break, when it has
traded, and `pineforge-live` refuses such a period.
When the market is closed for a day or for part of it and the list doesn't say so,
batch knows from the next bar that the period is over. A stream has no such bar
yet, and refuses it when it comes, because bars could have been lost before it. So
give the list (`session_holidays`, `session_corrections`) before the stream begins.

For overnight hours such as `1800-1700`, supply the exchange's trading days
before #strategy_stream_begin. Include days off with #strategy_add_syminfo_session_holiday.
If only the evening trades, a backtest can see that the following day had no
bars and count the evening toward the next date with daytime trading. Without
the calendar, a live run uses the date due by the usual hours: it cannot know
that the day will be quiet. The trading date, day, week or month boundaries
and `session.isfirstbar` can then differ.

This is the runtime model used by a continuously running strategy:

1. Call #strategy_stream_begin with every confirmed historical input bar.
2. If the feed uses markers, send one before the first trade. Feed normalized
   trades with #strategy_stream_push_tick, or pass one contiguous
   replay tape to #strategy_stream_push_ticks.
3. Call #strategy_stream_advance_time when the provider confirms no earlier
   ticks remain, including quiet periods. A wall clock alone does not prove
   that delayed source records have all arrived.
4. Call #strategy_stream_end, then snapshot cumulative state with
   #strategy_stream_fill_report.
5. Release report arrays with #report_free and the instance with
   #strategy_free.

## Run the tutorial

The repository ships a complete Python `ctypes` example. It uses the frozen
MACD tutorial strategy, warms on the first 640 confirmed candles, and converts
the remaining 32 candles into a deterministic ordered-trade replay:

```bash
bash tutorial/run.sh
python3 tutorial/run_stream.py
```

Expected output has this shape (trade and P&L values follow the frozen data):

```text
MACD historical -> realtime stream
  warmup:     640 confirmed 15m bars
  realtime:   32 bars from 128 ordered trades
  handoff:    2026-05-06 10:15 UTC
  processed:  672 input / 672 script bars
```

The tutorial's OHLC expansion keeps it self-contained. A production service
should normalize any provider payload into #pf_trade_tick_t before calling the
engine. Authentication, transport, symbol mapping, and provider-only metadata
remain outside the runtime.

## C lifecycle

```c
pf_strategy_t strategy = strategy_create(NULL);

if (strategy_stream_begin(strategy, history, history_n, "1", "1") != 0)
    fail(strategy_get_last_error(strategy));

/* A live service normally calls this once for every received trade. */
pf_trade_tick_t tick = {
    .timestamp = 1743206400123LL,
    .sequence = 1234567,
    .price = 1823.45,
    .quantity = 0.125,
};
if (strategy_stream_push_tick(strategy, &tick) != 0)
    fail(strategy_get_last_error(strategy));

/* Confirm elapsed bars even if the market was quiet. */
if (strategy_stream_advance_time(strategy, confirmed_boundary_ms) != 0)
    fail(strategy_get_last_error(strategy));
if (strategy_stream_end(strategy, 0) != 0)
    fail(strategy_get_last_error(strategy));

pf_report_t report = {0};
if (strategy_stream_fill_report(strategy, &report) != 0)
    fail(strategy_get_last_error(strategy));
consume(&report);
report_free(&report);
strategy_free(strategy);
```

Every `strategy_stream_*` call above returns `0` on success and `-1` on failure. Read
#strategy_get_last_error immediately after a failure.

An attempt to begin a stream that is already realtime is rejected without
replaying warmup, ending the active lifecycle, or disabling its action
observations. An overflowing tick-volume accumulation is rejected before
changing the forming bar's OHLCV or consuming the tick's timestamp/sequence.

These validation checks do not make every failure transactional. Errors after
processing starts can leave partially advanced state; discard/recover the
instance according to the input-processing failure contract. A plural tick
call retains repeated single-call semantics: an accepted prefix remains
applied if a later tick fails.

## Tick and bar semantics

For `pineforge-live`, Pine warmup and confirmed-bar feeds use the script
timeframe in both modes; omitted input defaults to that chart clock.
Closed bars can also be of a [finer timeframe](../../runner/README.md#finer-bars),
and the runner cuts the chart bars out of them. A ledger that a runner before 1.4.0
made of one-minute input with a coarser script must be replaced by a new
deployment. Feeds must contain actual bars of the input timeframe, labelled at
session-aware opening times. The market's calendar, its session and timezone, says
where each bar of the chart, and of a finer input, begins and ends: for every period
of seconds, minutes, days or weeks, on bars and on ticks, across a change of the
clock, a break at noon, a weekend and a new year. A live run asks it for the bar that
comes next and checks the bar that came. Nothing is checked ahead of time, so a live
run starts wherever a run over history starts. On `0930-1130,1300-1500`, for example,
60-minute bars open at 09:30, 10:30, 13:00 and 14:00. Other examples stand under
[Warmup and feeds](../../runner/README.md#warmup-and-feeds). A day off that the run
lists has no daily bar, a short day has one. This runner policy does not
change the direct engine API's independently configured input clock.
See [Upgrading from 1-minute input](../../runner/README.md#upgrading-from-1-minute-input)
for old-ledger delivery and external-position reconciliation. One minute
follows the same rule as every other chart: bars of the closed market are refused.

- Warmup bars must be strictly increasing, confirmed, and aligned to the
  input timeframe and session calendar. The first normalized trade belongs
  at or after the next input-bar open on that calendar.
- Timestamps may be equal but cannot move backwards. Non-zero normalized
  sequence values must increase strictly; use zero if the source has no stable
  ordering key.
- Prices must be finite. Scripts and native hosts with `BatchStructuralBars`
  accept zero and negative prices in warmup, confirmed bars and ticks, and
  NaN volume, as in a backtest. Other hosts require positive ticks. A tick's
  quantity is non-negative and adds to its bar's volume; one NaN makes it NaN.
- By default a Pine strategy calculates only at the close. Resting orders
  can trade at each state of the running chart.
- From trades, `request.security()` without lookahead and
  `request.security_lower_tf()` take an input bar once, when it is over, with
  all its trades. With lookahead the requested bar follows each trade, and it
  completes when the last input bar in it is over.
- A market order created at the preceding close fills at the first subsequent
  trade. Stops and limits follow the path between chart states described below.
- #strategy_stream_advance_time closes a bar whose time is over. A bar of a day, a week or a month stays
  open after the day's close until the next one opens or the run ends. Quiet time makes no bar, inside
  the session or outside it: only a trade opens one. A confirmed bar is missing only where the session
  and the run's lists of days off and short days have one, and the refusal names the first missing bar.
  A bar of days, weeks or months carries the opening of its first day with trading by session and lists.
- In a run by confirmed bars the same call says that nothing traded up to its time. No bar before that
  time is missing then, for example in a daily pause that the session doesn't name. The call makes no
  bar, calculates nothing and moves no order; a bar that opens before the time said is refused.
- Finer bars complete a chart bar when one of them reaches the end of its period. On `0930-1600` that is
  16:30 for the 60-minute bar of 15:30 and the next opening for a daily bar. So the run calculates such a
  bar, with the fills in it, at the first bar of the next session or when it ends. A pushed bar of the
  chart's own timeframe is calculated at once.

## One tick versus a contiguous replay

#strategy_stream_push_tick is the natural live-feed API. The plural
#strategy_stream_push_ticks is semantically identical and exists to avoid FFI
overhead during replay. One call can cover an entire memory-mapped tick tape;
it does not end a bar, checkpoint the strategy, or introduce a session
boundary between records.

## Ending and reports

Normally advance to a confirmed boundary and call `strategy_stream_end(strategy, 0)`. A run on
trades then calculates its last bar if the trading of that bar is over by the time last said, by the
session and the run's lists, whether or not its last inputs had a trade. Passing a non-zero `finalize_partial_input_bar`
explicitly treats the currently forming input bar as complete, which is rarely appropriate for a stopped live service.

#strategy_stream_fill_report may be used after ending to return the cumulative
warmup plus realtime result. The report follows the normal ownership rules in
[Report schema](@ref report_schema).

## Current calculation scope

If your feed sends markers, call #strategy_stream_push_calculation once
before the first trade, using a valid price and timestamp in milliseconds.
This tells the engine to wait for marked states for the rest of the run.
A marker adds no trade or volume. Only a marker matching the last price
in the running input slot supplies a chart state.

Each matching marker settles orders, even if the last trade is unchanged.
A script declaring `calc_on_every_tick` then reads the running chart. Each of
its calculations starts from the script as the bar before left it, as on
TradingView: what the calculation before wrote into a `var`, an array or an
object goes back, a `varip` keeps it, and an order that was sent stays sent.
Other scripts calculate only at the close. For those scripts, until the
first valid marker, each trade stands in for a chart state. A trade alone
never requests a script read. `pineforge-live --mode ticks` sends a marker after
each trade when the script declares `calc_on_every_tick`. In a host that sends
none, such a script has no state between a bar's first trade and its close.

The first trade still opens the bar. At each state the book visits newly
extended extremes, farther from the previous state's price first, then
the current price. Orders met on each leg fill at its end in priority
order, and all fills on the path share the state's time. At the
close the book finishes the remaining path before either kind of script
calculates. Ending without finalizing the bar finishes the remaining
path without calling the script.

Three aspects of the live fill model remain **OPEN**:

- **Equal distances — OPEN.** Compare the winning side of a cancelling
  pair on a tie between distances from the preceding state's price.
- **New bar — OPEN.** Compare a limit on the first ranged state of the
  next bar against its extreme, current price and limit level.
- **Distance measure — OPEN.** Compare a fill when the farther extreme
  from the preceding price has extended less than the opposite bound.

## Known issues {#streaming_known_issues}

- **`request.security` when the input and script timeframes are equal**
  (v1.0.0, v1.0.1). In a stream whose input timeframe equals its script
  timeframe, a strategy that requests its own chart symbol with
  `request.security` (including `ticker.heikinashi` of the chart symbol and
  requests at `timeframe.period`) stops receiving new requested values after
  the first realtime bar, so its live results can differ from a backtest of
  the same bars. Batch backtests are not affected. Workaround: run the stream
  with a script timeframe larger than the input timeframe (for example input
  `1`, script `5`), or use the batch backtest. **Fixed in 1.1.0 (#325).** This
  change feeds each newly observed confirmed bar to the
  requested-series evaluator, including equal-timeframe and Heikin-Ashi requests.

See [Lifecycle](@ref lifecycle) for handle ownership and
[FFI from Python](@ref ffi_python) for the complete POD mirrors.

## Native runner report channel

The optional native runner mirrors reports after input commit. Plain
`--report-jsonl` and `--report-jsonl=full` emit full cumulative documents;
`--report-jsonl=delta` retains the v1 delta stream. The explicit new
`--report-jsonl=delta-v2` emits change-only fields and array replacement
suffixes, plus `kind` and ratio freshness outside the reconstructed document.
Every v2 record carries `ratios.as_of_input`. Every input record starts with
`input_cursor`; no warmup/replay record is emitted. A stale terminal cursor
can receive one ratio-only `final` record, followed by the operational summary.

Use `report --delta-base --ledger PATH --at-input C` to bootstrap a v2
consumer with the raw cumulative document and its ratio metadata, then apply
cursor C+1. Ordinary `report` refreshes exact ratios. The change-only envelope
bounds emitted bytes and serialized rows per input on the 10,000/100,000-input
work populations. Ratio scheduling is a separate later change; v2 retains
the existing ratio interval policy and whole-curve passes. The envelope does
not bound report memory. The complete wire contract and compatibility
notes are in the [native runner guide](../../runner/README.md#delta-v2-report-stream).
The runner also reports advisory disk usage and exhaustion projections;
`--ledger-warn-free-fraction F` defaults to 0.8 and never removes readiness.
