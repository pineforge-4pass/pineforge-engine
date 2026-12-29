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
#strategy_last_run_status; no warmup or realtime computation starts. A setter
without a return value that failed refuses the next begin in the same way, with its
own message. The begin after that one goes on, without the value that was refused. An
already-active stream keeps its begin-time settings until it ends.
After a failed stream begin, recreate the strategy handle before starting again.

The optional **native C++ `pineforge-live` executable** in this repository
uses this lifecycle directly. It includes native normalized-feed transport,
SQLite recovery and order-action webhooks; see the
[native runner guide](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md).
Webhooks are optional: use `--webhook-routes` for per-action routing or read
committed actions with `pineforge-live actions --ledger L --after N --follow`, where N is the place
of the last line that your program has had from this ledger, 0 if it has had none. **Let it write
that number down after each line: started again with 0 it gets every order of the run once more. A
new ledger counts from 1 again: there it starts with 0, for with the old number the first orders of
the new run never reach it, and nothing says so.**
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
- On a day that closes early a request within the day has, over history, the price of
  the closing row one chart bar before that row, as in Pine. Live gets it with the row.

These look-ahead differences are deliberate, like TradingView history versus
realtime. They are not emulated by supplying future data to live execution.
Batch also tolerates gappy historical exports, but a stream refuses a missing
confirmed bar: the feed adapter must recover it from REST or stop, never invent
a candle. Where nothing traded there is no bar to recover: the adapter calls
#strategy_stream_advance_time before it pushes the next bar. Pine streams refuse
`calc_on_order_fills` because a fill cannot trigger a script calculation. With
`calc_on_every_history_tick` the warmup has history ticks, as in batch, and the
live bars have none.

Engines 2.0.0 (images 2.0.0 and 2.0.1) and 2.0.2 had faults in live runs that no backtest
had. They are mended here. If you run one of those versions:

- With 2.0.0 leave all closing prints out: one more bar, or trades, stamped at the close
  itself. A requested bar of less than a day that the close cuts short, such as the last
  hour of `0930-1600`, counted as finished before its print had come.
- With 2.0.2 leave them out, and don't set `closing_prints`, where a break inside the
  trading day cuts a bar of your chart short, such as the bar of 11:30 on an hourly chart in
  Hong Kong: it came only with the first row behind the break. Do the same on a chart of
  weeks or months made of shorter bars, which didn't start with prints, on hours round the
  clock, such as `1700-1700`, and in a program of your own beside a list of all trading
  days (`symbol_calendar_days`).
- With both don't run a chart of two, three or five days with `pineforge-live`. It counted
  every day from 1 January, those without trading too, and its backtest counts the dates
  that trade. So the live run had other bars.
- With both leave the day numbers out on corn, wheat and soybeans, `1900-0745,0830-1320`:
  with them the run stopped at its start or behind a weekend.
- With both write the night first on a market with a day and a night, such as
  `1500-0500,0845-1345`. With the day first a requested bar of two or three days that ends
  with a Friday came one row late in 2.0.2, and in 2.0.0 such bars held other days.
- With both, in a program of your own that begins a live run at a day's close, a request of
  `close[1]` with `lookahead = barmerge.lookahead_on` for a timeframe below a day was one bar
  too old until the first of its bars had passed. In 2.0.0 such a program also got a chart
  bar of two or three days that ends with a Friday one row late, on hours such as
  `1900-0745,0830-1320`.

**If you aren't sure about closing prints, leave every one out, of the feed and of the
history file, and don't set `closing_prints`.** With a feed of finished bars
`pineforge-live` then makes the trades of its backtest on every market and every chart that
we have played, charts of several days, of weeks and of months among them, but for the first
two cases below, if a night is written in front of its day, with a comma
(`1500-0500,0845-1345:23456`; for corn, wheat and soybeans see below), if the hours name the
weekdays, if the days off and the days with other hours are named one by one
(`session_holidays`, `session_corrections`), not by a list of all trading days, and if each
timeframe that the strategy requests is a multiple of the chart's. A closing print is one
more trade or bar, stamped at the close itself, such as 16:00.

**One advice for every market: name the weekdays,** such as `0930-1600:23456`,
`1500-0500,0845-1345:23456` or, for corn, wheat and soybeans, `1900-0745U0830-1320:23456`.
The [market profiles](@ref market_facts) name them for you, and only `24x7` has none.
Without them a week's bar comes to a live run with the next week's first row, and so does
the bar of a month that ends on a Saturday or a Sunday, and their orders go out that much
later. And written with a comma, `1900-0745,0830-1320`, corn, wheat and soybeans then have
the time of Friday's evening instead of Sunday's on Monday's bar of a chart of days, and on
each bar of weeks, which a script reads in `dayofweek`.

**Set `closing_prints` only if your feed sends these prints every day, and say what it
sends:** `last` for one print at the last close of each trading day, `all` for one in front of
each break inside that day as well, such as noon or the end of a night. If it is set and a
print doesn't come, on one day or ever, the run waits for it: what ends with that close comes
one bar late, and the strategy can make other trades than its backtest. The run names the
first such close in the warning `closing_print_missing`. If a print is missing, hand it in
yourself: one more bar, stamped at the close, with the last price and volume 0, in the feed
and in the history file. In our test every trade was the backtest's again. If the real one
still comes behind it, leave it out: a second bar at the same close stops the run.

This is left; every case that we know stands in
[#1810](https://github.com/pineforge-4pass/pineforge-engine/issues/1810):

- **A chart with early and late bars where the regular hours begin or end inside one of its
  bars,** such as 9:30 on a chart of an hour for a US share: `pineforge-live` makes a
  requested day, week or month from whole chart bars, a backtest from the finer ones. So its
  open and its volume differ, at times its high or low, and its close where the regular hours
  end inside a bar, as at 17:30 in Germany, or behind a half day. So do the trades of a
  strategy that reads them, in 2.0.0 and 2.0.2 as well, and nothing warns of it yet. Take a
  chart whose bars begin and end with the regular hours, such as 5, 15 or 30 minutes, or the
  regular hours alone.
- **Corn, wheat and soybeans on a chart of several days, such as `2D`, `3D` or `5D`, that is
  made of bars of days:** between November's and March's change of the clocks a bar that
  begins on a Monday carries the time of Friday evening in a live run, where the backtest
  has Sunday's. Prices and sizes are the same, but the list of trades has another time
  there, and a strategy that reads the time or the weekday can trade otherwise. Hand in
  shorter bars, such as 30 minutes, or leave the day numbers out on these charts:
  `1900-0745U0830-1320`.
- **A request that isn't a multiple of the chart's timeframe,** such as an hour on a chart of
  45 minutes, 45 minutes on one of 30 or 90 on one of 60, with a feed of finer bars:
  `pineforge-live` makes it from the chart's bars, a backtest over the finer bars from those,
  so the trades differ. The run says so on the screen (`request_timeframe_not_multiple`).
  Test over bars of the chart's own timeframe, then every trade is the same; or request a
  multiple.
- A closing print has to fit the feed's own bars: with bars of 15 minutes one at 13:20 stops
  the run, with bars of 1 or 5 minutes it goes through.
- On hours round the clock, such as `1700-1700`, a chart of single days made of shorter bars
  gives Friday's closing print a bar of its own. If the strategy requests a week there, the
  live run can part from its backtest: leave the print out.
- On the same hours a closing print in front of a day off has the very time at which the day
  off would open. The next trading day shows this time as its opening, in a backtest as well,
  and a live run on a chart of days or longer that is made of shorter bars can stop there. The
  run names the first one in the warning `closing_print_before_day_off` (@ref report_schema).
  Leave all closing prints out there, and don't set `closing_prints`.
- A chart of two, three or five days is made of shorter bars, such as `--input-tf 1D`. From
  ready bars of its own length, or from single trades, the run stops at its start on a market
  that closes on some days.
- On `1900-0745U0830-1320:23456` the bar of 8:00 on a chart of an hour has the time 8:30 in a
  live run. Its prices and its `time_close` are the backtest's, but a script that reads `time`
  or `hour` on it can trade otherwise.
- In a program of your own on the library a request with `lookahead = barmerge.lookahead_on`
  can come early on hours that have a `U`: write the comma. `pineforge-live` refuses such
  scripts at their start.

The order in which the hours name a day and a night says where the trading day begins.
With `0845-1345,1500-0500` it begins at 8:45, and the night behind it belongs to the same
trading day, Friday's night to Friday's week. With `1500-0500,0845-1345` it begins on the
evening before, and Friday's night opens Monday's trading day. So the two forms can give
different days and trades, in a backtest as well.

With a margin a live run on trades can sell at another price than a backtest over the
same bars: it looks at every trade, the backtest at the four points of a bar.

A chart of several days that the run joins from shorter bars, such as `3D` from
30-minute bars, counts the dates that trade, in batch and in a stream alike;
`pineforge-live` 2.0.0 and 2.0.2 don't (@ref backtest_vs_live). The
history ticks count all dates from 1 January. Where that makes other bars, a script
that declares `calc_on_every_history_tick` is refused, in batch and at the begin of a
stream alike. On a chart of single days it has the bars of every other script, also
where trading on a day off counts for the next day.

Feed a live run of your own on such a chart with daily bars or shorter ones. Bars of `2D` or `3D` as
the stream's own input count all dates from 1 January, too, while those of a market count
the dates that trade. So one of these is refused behind a weekend as `off the input grid`,
and the run stops. Round the clock both counts are the same. Batch takes them all.

If the first row of such a chart of several days lies inside a period that opened
before it, that period is no bar of the chart, in batch and in a stream alike. The
script runs from the next period on. Its requests read all rows, those before too. An
order that its C++ host sends before the first row waits for the chart's first bar.

A requested period ends on its last bar by the hours of the market and by the
run's list of days off and short days, in batch and in a confirmed stream alike.
A requested bar that opens in a break and ends at the extended close before
it (@ref mtf) comes earlier in batch. A stream shows it after the break, when it has
traded, and `pineforge-live` refuses such a period. On hours that begin a day in the
evening and leave less than a bar before the close, such as `1500-0500,0845-1346` on a
chart of 15 minutes, batch shows all that ends with the day on the bar of 13:30 when no
bar opens at 13:45. A stream waits for that bar. If your feed has none, name the time
with #strategy_stream_advance_time, and it all comes with the first bar of the next
session. With the minute written as extended hours, `0845-1345E0845-1346`, nothing waits.
When the market is closed for a day or for part of it and the list doesn't say so,
batch knows from the next bar that the period is over. A stream has no such bar
yet, and refuses it when it comes, because bars could have been lost before it. So
give the list (`session_holidays`, `session_corrections`) before the stream begins. Name every
day off in it: else a week that begins with one can show an earlier `time` than its first
trading day. The list of all trading days (`symbol_calendar_days`, see @ref live_surface) says
it as well.
An exchange can have one daily bar for a holiday and the next trading date. This date can
also bring a bar of its own, so a chart bar that ends with it waits for the next row, or
for the time of the close (#strategy_stream_advance_time).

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
call checks all its trades first and takes none of them if one is refused. After
an error in the calculations, the trades before it stay applied.

## Tick and bar semantics

For `pineforge-live`, Pine warmup and confirmed-bar feeds use the script
timeframe in both modes; omitted input defaults to that chart clock.
Closed bars can also be of a [finer timeframe](../../runner/README.md#finer-bars),
and the runner cuts the chart bars out of them. On a chart of several days, such as `3D`,
the strategy joins them itself, as in batch. A ledger that a runner before 1.4.0
made of one-minute input with a coarser script must be replaced by a new
deployment
([how a run is begun anew](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#begin-a-run-anew)). Feeds must contain actual bars of the input timeframe, labelled at
session-aware opening times. The market's calendar, its session and timezone, says
where each bar of the chart, and of a finer input, begins and ends: for every period
of seconds, minutes, days, weeks or months, on bars and on ticks, across a change of the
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
- A run by trades that starts inside a chart bar opens that bar with its first
  trade, and an order that waited for the bar trades there; TradingView fills it
  at the bar's real open. Hand in the trades of that bar from its opening on, and
  the run does the same.
- Fed by trades, a fill of a Pine strategy has the time of a trade: the one at
  which it happens or, behind a calculation, the last one before it. So an order
  that fills on the bar's close has the time of the bar's last trade. An order
  that the trades between two calculations have met is booked at the second one,
  and has the time of the last trade before it. The list of trades and the order
  actions show this time. Fed by bars, a fill has the opening time of its bar.
- #strategy_stream_advance_time closes the elapsed bars. A bar of a day, a week
  or a month ends with the trading of its last day, by the session and the run's
  lists. For a native host, each quiet in-session interval is a zero-volume
  bar at the last price, unless its run sets `quiet_interval_bars` to `false`;
  a Pine strategy gets no bar there. Intervals outside the configured syminfo
  session are skipped, so closed markets do not acquire synthetic bars. A
  confirmed bar is missing only where the session and the run's lists of days
  off, of short days and of all trading days have one, and the refusal names the
  first missing bar. With none missing, it names the bar itself if that lies
  outside the hours and on no day of the list of all trading days. Hours with a
  night apart from the day that name their days, such as
  `1900-0745,0830-1320:23456`, put Monday's night on Friday's evening. If the
  market trades it on Sunday's, the bar that opens the night there shows it:
  none is missing before it, and one that is missing behind it stops the run as
  on any other evening. Write corn,
  wheat and soybeans as `1900-0745U0830-1320:23456`. `U` counts the bars on from the
  night's opening: those of an hour open at 7:00, 8:00 and 9:00, while behind a
  comma the day begins with a bar of its own at 8:30. Without the day numbers a week's bar
  comes to a live run only with the next week's first row. A
  bar of days, weeks or months carries the opening of its first day with trading
  by session and lists. A feed can also stamp every bar of weeks or months with
  another time, such as midnight: the bar is then the one of the first trading
  behind its stamp. A daily bar stamped at midnight, by the exchange's clock or in
  UTC, is the bar of that date, also where this midnight lies in the evening of the
  day before, as it does in New York in winter beside `0400-2000`. So Monday's bar
  follows Friday's. A Pine strategy fed with the chart's own bars of a day or a week
  doesn't notice a missing one if they are stamped at midnight, ahead of their hours.
  With the stamp of their opening it stops there and names the bar.
- A Pine strategy's chart of days, weeks or months that the run joins from shorter
  bars holds the trading in the hours alone (@ref mtf). A trade outside them only
  tells the time. One stamped at the close itself still counts, and so does one in the
  minute by which hours such as `0845-1345E0845-1346` go on behind it. Where the feed
  has announced its closing prints, each trade of the bar that opens there counts, too.
  With `session_kind` `extended` all of them do.
- In a run on confirmed bars the same call says that nothing traded up to its
  time. No bar before that time is missing then, for example in a daily pause
  that the session doesn't name. The call makes no bar, and a bar that opens
  before that time is refused. A native host
  that runs on bars sets `quiet_interval_bars` to `false`: otherwise a call
  before its first bar makes bars of the quiet intervals, and the run then takes
  only trades. A program under `pineforge-live` sets it in `prepare_native_begin`;
  the file for `--native-config` has no key for it.
- Where the input is shorter than the script timeframe, the close, a break or a
  listed early end can cut the last bar of the chart short, such as the last hour
  of `0930-1600`. That bar is calculated once the run has been told that its
  trading is over: by a confirmed bar, which tells the time of its own end, or by
  #strategy_stream_advance_time. It doesn't wait for the next day's first input.
  A trade that still comes for it is in no bar of the chart, and no order of a
  script sees it. A confirmed bar is refused there, for such a feed doesn't fit the
  hours. Behind the close of a date with hours of its own the usual hours still run,
  and some feeds go on. There a confirmed bar is taken as well. It is in no bar of
  the chart either, and no order trades in it, but requests read it like every other
  one. The run names the first such bar or trade in the warning `bars_in_no_chart_bar`
  (@ref report_schema). A pushed bar of the chart's own timeframe is calculated at once.
- A closing print is one more bar, or trades, stamped at the close itself. If you aren't
  sure, leave every one out, of the feed and of the history file. A feed that sends them
  says so before the run with `closing_prints`, which has three values:
  - 0, or `false`: it sends none. This is the default.
  - 1, or `last`: it sends one at the last close of each trading day alone.
  - 2, or `all`: it sends one in front of each break inside that day as well, such as 12:00
    for `0930-1200,1300-1600` or the end of a night that opens the day.

  `--syminfo closing_prints=all`, the file with the facts of a symbol and a native config
  take the numbers and the words. On hours with a break `pineforge-live` takes no 1 and no
  `true`: they leave open what the feed sends there, so it names the times and asks for one of
  the two words. In a program of your own it is the number:
  `strategy_set_syminfo_metadata(s, "closing_prints", 2)`.

  The chart's last bar in front of such a close then waits for the print, a later input or
  a time behind the close, and holds the print, as in a run over all bars at once. So does
  a requested bar that holds it, also where the print makes a chart bar of its own, as at
  16:00 on 15 minutes. Say no time behind the close before the print has come: the day is
  over then, `pineforge-live` refuses the print, and the run stops. At an early close that the run was told the print belongs in the
  feed, too: the chart's bar and a requested day wait for it. A feed that trades on behind
  an early close must not set it: a live run would take the bar at that close for the
  print, and the day's value would differ by that bar from a run over history.

  Say what the feed sends, not more and not less. With 1 nothing waits in front of a break.
  If a print comes there all the same, the run names the first in the warning
  `live_input_at_a_close` (@ref report_schema): set 2 if the feed sends one there each time,
  else leave it out, of the history file as well. `pineforge-live` refuses a history with such
  a print and names its time.
- Without that setting a bar stamped at the usual close that belongs to the chart's bar just
  ended is refused, and the refusal names the setting. A trade that is stamped at a close,
  and such a bar of the chart's own timeframe, the run takes. It names the first one in the
  warning `live_input_at_a_close` (@ref report_schema). A run over history reads a closing
  print otherwise in its requests, so these, and with them trades, can differ. If the feed
  sends closing prints, set `closing_prints` or leave them out. If it stamps each bar at its
  end, stamp the bars at their openings. If it goes on behind the close, leave out what comes
  then or give the run the longer hours.
- Engine 2.0.0 needs a feed without any closing print, and 2.0.2 one without those in front
  of a break: [Backtest vs live](@ref backtest_vs_live) says where it needs one without any.

## One tick versus a contiguous replay

#strategy_stream_push_tick is the natural live-feed API. The plural
#strategy_stream_push_ticks gives the same run for the same trades and exists to avoid FFI
overhead during replay. One call can cover an entire memory-mapped tick tape;
it does not end a bar, checkpoint the strategy, or introduce a session
boundary between records.

## Ending and reports

Normally advance to a confirmed boundary and call `strategy_stream_end(strategy, 0)`. It
calculates the last bar if the trading of that bar is over by the time last said, by the
session and the run's lists, whether or not its last inputs had a trade. Passing a non-zero `finalize_partial_input_bar`
explicitly treats the currently forming input bar as complete, which is rarely appropriate for a stopped live service.

#strategy_stream_fill_report may be used after ending to return the cumulative
warmup plus realtime result. The report follows the normal ownership rules in
[Report schema](@ref report_schema).

## Starting pineforge-live again {#streaming_restart}

After a stop or a crash, start `pineforge-live` with the same command. It keeps the
state of the run beside the ledger, in `<ledger>.state`. A new start loads the last
state and plays only the inputs after it, and checks each of them against the
ledger. The trades, the order actions and the report are those of a run that never
stopped.
**If its orders go to an address, or to a program of yours that deals them, decide first whether
the run is to go on.** What it missed while it stood still sends its orders at this start, all at
one moment and at the price of that moment. An order that was on its way at the stop is sent once
more, and one that was tried in vain isn't sent at all. A program that reads the orders with
`pineforge-live actions` goes on behind the last line that it has had (`--after N`): with `--after 0`
it gets every order of the run once more. Step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
says when to go on, and how, and when to begin anew instead.


Measured with a small script and a year of one-minute bars in the ledger, which has about
3 GB by then: the run was ready again 4 seconds after a clean stop, and a crash of the
runner adds about 4. After a restart of the computer the ledger comes from the disk first;
with a network disk it took 37 seconds. Without the state every input is played again,
which took a little over two minutes.

This holds for every converted script that `pineforge-live` accepts, on bars or on
trades, with a memory limit or without, except the runs below. The state has all
that the script keeps: its variables, arrays, maps, matrices and objects, its
indicators, its drawings and its requests of the chart's own symbol, also those
inside another request.

These runs keep no state, and the runner says so. Their next start plays every input
again, which gives the same result and takes longer:

| The run | What the runner says |
|---|---|
| A program in C++ | `only the run of a script is saved, and this is a program` |
| A script whose request inside another request reads an object that is made anew on every bar and holds a `var` array | for an array of floats `the state points at a std::vector<double> that is not saved ahead of it` |
| A strategy written by hand that doesn't name its members | `the script does not tell what it keeps` |
| A strategy written by hand that makes requests while it runs and doesn't say what they keep | `the script does not tell what the requests keep that it makes while it runs` |
| A strategy written by hand, once it sends a native order of its own | `a program with orders of its own is not saved yet` |
| An older strategy library that doesn't name its engine | `its library does not say which engine it was built with` |

The strategy that sends a native order is saved until the first one, and its next
start goes on from there.

A state that is damaged or cut short, or that doesn't fit the ledger, is not used. The
runner names the reason and plays every input again. So you can delete the file at
any time, but for a run of 2.0.2 with about three thousand positions open at once: it doesn't start
without the file ([the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) has a row on that).

A ledger belongs to one build of the script and one set of settings. When you compile
the script again, also for a new version of PineForge, or change a setting, the start
ends with `native ledger deployment identity or schema mismatch`. Put back what you
have changed, or begin the run anew. With an address for your orders another name behind `--ledger`
alone sends every order since the end of the history once more: the guide says
[how a run is begun anew](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#begin-a-run-anew).

The [runner guide](../../runner/README.md#the-saved-state) says when the state is
written and what it costs.

## Current calculation scope

If your feed sends markers, call #strategy_stream_push_calculation once
before the first trade, using a valid price and timestamp in milliseconds.
This tells the engine to wait for marked states for the rest of the run.
A marker adds no trade or volume. Only a marker matching the last price
in the running input slot supplies a chart state.

Each matching marker settles orders, even if the last trade is unchanged.
A script declaring `calc_on_every_tick` then reads the running chart.
Each of its calculations starts from the script as the bar before left it, as
on TradingView: what the calculation before wrote into a `var`, an array or an
object is undone, a `varip` keeps it, and an order that was sent stays sent.
Other scripts calculate only at the close. For those scripts, until the
first valid marker, each trade stands in for a chart state. A trade alone
never requests a script read. `pineforge-live --mode ticks` sends a marker after
each trade when the script declares `calc_on_every_tick`. In a host that sends
none, such a script has no state between a bar's first trade and its close.

TradingView doesn't settle orders at every trade. It takes a state of
the chart about every 0.2 to 1 second, and the orders of every script
meet the prices there, also of a script that calculates only at the
close. A script declaring `calc_on_every_tick` that trades a lot gets
fewer states, in recorded runs about one every 2.5 seconds. Where each
trade stands in for a state, a stop, a trail, a margin call or the close
of a risk limit can trade a moment earlier or later than on TradingView,
and at another price. Markers at TradingView's own states leave none of
these differences. Your feed can't see which states those are, so single
trades of a live run can still differ. One difference is left even at
its own states for a script declaring `calc_on_every_tick`: TradingView
can settle orders at a state without calculating the script there. A
marker does both, so such an order trades at the next marked state.

Compare a live run with TradingView trade by trade only for a script
that calculates at the close. With a marker at every update of the
chart, every fill agreed in 36 of 45 recorded runs of such scripts; in
the nine others a margin call, a stop or a trail met its price at
another state. A script that calculates at every state and trades at
many of them gets other calculations than on TradingView, and trades
differently.

For a native host a marker does nothing unless the host takes it. A C++ host
says so with `NativeStrategyHost::native_stream_marks`: with `Price` each
matching marker calls `on_native_recalculate` with the reason `Tick`, and with
`Calculation` that call also counts as a calculation: an order of the account that
waits (`order_rules.account_closes_wait`) trades right after it. Such a host gets
the bar that the stream leaves open in `finish_stream_prices`.

The first trade still opens the bar. At each state the book visits newly
extended extremes, farther from the previous state's price first, then
the current price. Orders met on each leg fill at its end in priority
order, and all fills on the path share the state's time. The account
looks at the end of each leg too, after the orders, and sees no price
between two states. A margin call it finds trades at the next price of
the path, after the calculation there, or at the next state. The end of
the bar is such a state too: what the calculation at the bar's last
update has sent and a margin call that waits trade there at the closing
price, before either kind of script calculates. Ending without
finalizing the bar finishes the remaining path without calling the
script.

TradingView's recorded live runs show the rest. Of two new extremes the
one farther from the preceding state's price comes first, even if the
other has gone farther past its old mark; at equal distances the high
comes first. A limit that waits for a new bar fills at its own level at
the bar's first state, or at the open if the bar opens beyond it.

TradingView itself doesn't look at every state of a script that calculates
only at the close. Its server looks at moments of its own, on a chart of five
seconds two or three times in a bar, and each look takes the bar as it stands
then (recorded). A stop that the price has passed in between is booked at the
next look, at the bar's new high or low. Here it is booked at the state that
passes it.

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
