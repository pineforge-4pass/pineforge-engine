# Timeframes {#timeframes}

@tableofcontents

PineForge separates two distinct timeframes:

- **Input TF** — the cadence of the bar feed you push in (`pf_bar_t[]`).
- **Script TF** — the cadence the strategy script believes it's running on.

When script TF > input TF, the runtime aggregates input bars up to
script-TF parent bars before evaluating the strategy. When they're
equal (the common case), aggregation is a pass-through.

## Specifying timeframes

```c
run_backtest_full(s, bars, n,
                  /*input_tf */ "5",
                  /*script_tf*/ "60",
                  ...);
```

| Form | Meaning |
| --- | --- |
| `""` (empty) | Auto-detect from bar timestamps. For `script_tf`, defaults to `input_tf`. |
| `"1"` | 1 minute. |
| `"60"` | 1 hour. |
| `"1D"` | 1 day (calendar). |
| `"1W"` | 1 week (calendar). |
| `"1M"` | 1 month (calendar). |
| `"15"` | 15 minutes. |
| `"240"` | 4 hours. |

The format follows TradingView's TF strings. Hours have no letter: write
`"240"`, not `"4H"`. A text that is no timeframe stops the run. A letter without
a number means one of its unit: `"S"`, `"D"`, `"W"` and `"M"` are `"1S"`, `"1D"`,
`"1W"` and `"1M"`. A run with bars of `"1D"` and a script of `"D"` is a pass-through.

## Auto-detection

If `input_tf == ""`, the distance between the bars is the timeframe: the most
frequent one between consecutive `pf_bar_t::timestamp` values (the first 100).
Nights, weekends and missing bars lengthen some distances and do no harm. Every
distance that is a timeframe counts: 30 seconds, 45 minutes, a day, two weeks or
a month.

Where the distance is no timeframe (90 seconds), or where it could be one of
several (two daily bars over a weekend, or two bars a day on a market that never
closes), the run stops and asks for `input_tf`. A single bar has no distance: a
live run and a run with the bar magnifier ask, too.

A `script_tf` tells more. When more of these distances are as long as its bars
than shorter, the bars are the chart's own, and nothing is asked: `"3D"` on a
market with weekends, `"1M"` with a February, or `"240"` with two bars a day.

## Aggregation

When `script_tf_seconds > input_tf_seconds`, the runtime groups input
bars into script-TF parent bars:

- **Ratio aggregation** — used when both TFs are intraday and the ratio
  is exact (e.g. 5m → 60m groups 12 input bars per parent).
- **Calendar aggregation** — used when the script TF crosses a
  day / week / month boundary. Respects the configured timezone for
  boundary detection.

The report's `script_tf_ratio` field exposes the resolved ratio:

```c
printf("Aggregating %d:1 (input %ds, script %ds)\n",
       r.script_tf_ratio,
       r.input_tf_seconds,
       r.script_tf_seconds);
```

## Time, sessions, and timezones

Pine functions like `time(timeframe.period, "0930-1600")` and
`timeframe.change(...)` are evaluated in the **exchange timezone**
attached to the strategy script.

The runtime carries a `tz_util::ScopedTimezone` mutex around timezone
changes — concurrent backtests on different timezones are safe, but
each handle should stay on a single thread. See [Lifecycle](@ref
lifecycle) for the threading rule.

A bar of 1440 minutes is one part of a trading day. Most days have one part, and
then `"1440"` has the opening and the close of the day. A comma in the hours parts
it: with `1500-0500,0845-1345` the night and the day are a bar each, for
`time("1440")`, `time_close("1440")` and `timeframe.change("1440")`, in a request
and on a chart. A pause at noon is written with `U`, as in `0900-1130U1230-1500`,
and parts nothing: that day is one bar. Trading on a day that is off counts for the
next trading day, and it is a bar of its own, too. `"1D"` stays the whole day.

### Holidays and dates with hours of their own

`strategy_add_syminfo_session_holiday` lists a date as off, and
`strategy_add_syminfo_session_correction` gives a single date hours of its own.
A date with hours of its own is a trading date with exactly these hours, also
when it is listed as off. Trading on any other date that is off belongs to the
next trading date.

In `time()` and `time_close()`, bars in minutes count from the day's own opening
there. On a day with the hours `1100-1600`, `time("240")` gives 11:00 and then
15:00, and `time_close("240")` gives 15:00 and 16:00. A request,
`timeframe.change()` and a chart that the run joins from shorter bars still count
them from the usual opening.

A chart can have a few bars behind the close of a day that ends early, while the
usual hours still run. As recorded on TradingView, such a bar belongs to no day:
`time("D")`, `time_close("D")` and `time_tradingday` are `na` there, and
`timeframe.change("D")` is false on it and on the first bar of the next day.
Periods of two or more days, such as `"2D"`, go on over it.

One example each, for a market whose Monday begins on Friday evening. `F` and a
number after a time count the days before the trading date:

- A Monday that is off has the hours `1730F3-0715F2`. It is a trading date, and
  it ends on Saturday at 07:15.
- A Monday is only off. The Friday evening before it belongs to the Tuesday, so
  `time("D")` names Friday 17:30 until Tuesday's session ends.

`time()` and `time_close()` can name another bar, with `bars_back` below zero or
with `timeframe_bars_back`. On an intraday or a daily chart whose data lack bars, a
run that lists a date as off counts the missing bars, too, by the usual hours and
the listed dates. So list every holiday and every short day: a date that no list
names has the usual hours. A run that lists all of its trading days counts them the
same way. Without either, only later bars are counted so, inside one trading day or
on a market that never closes. `bars_back` above zero reads the bars of the data
alone.

The bundled runners take both lists, as `"session_holidays": [20250704]` and
`"session_corrections": [[20250703, "0930-1300"]]`: in the chart's `--syminfo`
file, in a symbol's `syminfo` of the `--symbol-feeds` index, and in the
`runtime_overrides` of `scripts/run_strategy.py`.

## request.security() interaction

A `request.security(symbol, timeframe, expr)` call site has its own
target timeframe, separate from script TF. The runtime evaluates the
inner expression on the **target TF** and feeds the result back to the
caller.

When the request TF > script TF, the runtime returns:

- The most recent **complete** target-TF bar's value, **plus**
- An optional **partial** value for the still-forming target-TF bar
  (depending on `lookahead` and `gaps` arguments).

These are counted in `pf_report_t::security_complete_total` and
`pf_report_t::security_partial_total`. Per-site counters live in
`security_diag[i]`.

Every requested bar, one within a day as well as a day, a week or a month, is
complete on the first chart bar that reaches its end. The bar that opens the
period is asked like every later one, so a week with a single trading date is
complete on that date.

With a list of trading days (`session_holidays`, `session_corrections`) the list
says when a day ends: the days that it names at their own close, all others at
the usual one. Where the chart's bars stop before that, the value comes with the
first bar of the next trading day. Without a list the type of the symbol says
whether an early end completes a requested bar: no for `forex`, `cfd` and
`crypto`, yes for every other type, whose value comes with the day's last bar.
The run warning `request_ended_next_day` counts the days whose value came with the
next day's first bar, and names the first of them.

A run can be given all of its trading days instead (`symbol_calendar_days`, see
@ref live_surface). They follow the same rule: a day, several days, a week or a
month ends with the last listed day in it, at that day's close. Dates after the
last listed day have the usual hours.

For the lower-TF surface (`request.security_lower_tf`) — including the
codegen contract, validation rules, and how to hand finer bars in — see
@ref mtf.

## Practical guidance

- For trade-list parity with TradingView, set both `input_tf` and
  `script_tf` explicitly to match what was selected on the chart.
- For research workflows, leave `input_tf = ""` and let the runtime
  auto-detect; set `script_tf` to your strategy's intended cadence.
- If `script_tf_ratio == 1` and `needs_aggregation == 0`, the runtime
  is in pass-through mode (cheapest path).
