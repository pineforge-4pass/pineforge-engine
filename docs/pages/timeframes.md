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
changes. Every `.so` has a mutex of its own, so run what is to run at the same
time in a process of its own. See [Lifecycle](@ref lifecycle) for the threading
rule.

A bar of 1440 minutes is one part of a trading day. Most days have one part, and
then `"1440"` has the opening and the close of the day. A comma in the hours parts
it: with `1500-0500,0845-1345` the night and the day are a bar each, for
`time("1440")`, `time_close("1440")` and `timeframe.change("1440")`, in a request
and on a chart. `bars_back` and `timeframe_bars_back` step from part to part, too.
Trading on a day that is off counts for the next trading day, and it is a bar of its
own, too. `"1D"` stays the whole day. Where the hours go on for a moment behind the
close, as in `0845-1345E0845-1346`, `time_close("1440")` is 13:46, as `time_close` is
on the last bar of a shorter chart, and `time_close("D")` is 13:45.

Where `U` joins a night and a day, a trading date can last longer than 24 hours, such as a
Monday's that opens on Friday's evening, or one for which a day off before it trades. On a
shorter chart `time_close("1440")` counts on from its opening then, over the weekend and
the day off, as recorded on TradingView: from 17:00 on Friday to 17:00 on Saturday, and so
on up to the date's own close. So does `time_close()` for minutes that don't divide a day,
such as `"420"`, and both do with `bars_back`, too. The bars of a chart or a request of
1440 minutes still last as long as the date or their part of it.

In some markets a Monday opens on Friday's evening. For the index futures of three of them write the
hours just so, and name every day off as well (`session_holidays`):

<table>
<tr><th>Index future of</th><th>What you write as its hours</th></tr>
<tr><td>Taiwan</td><td><code>1500-0500,0845-1345E0845-1346:23456</code></td></tr>
<tr><td>Hong Kong</td><td><code>1715F-0300A1700U0915-1200U1300-1630:3456|1715F3-0300F2U0915-1200U1300-1630:2#20260720/1700F-0300U0915-1200U1300-1630:3456|1700F3-0300F2U0915-1200U1300-1630:2</code></td></tr>
<tr><td>Osaka, since 5 November 2024</td><td><code>1700F-0601U0845-1546:3456|1700F3-0601F2U0845-1546:2</code></td></tr>
</table>

Taiwan's bars begin anew in the morning, so a comma stands there: with a `U` in its place, as in
`1500-0500U0845-1345:23456`, the bars of a chart of hours would count on from the night into the day.
`E0845-1346` takes in the last price, which is printed in the minute behind the close. For Taiwan take
[the ready file](https://pineforge.dev/markets/) if you can: it has these hours and the days off. Its
note names the days without trading that aren't among them yet.

In Hong Kong and Osaka the bars do count on from the night into the day: that is the `U`. What stands
behind the `|` is Monday's, where `F3` names Friday and `F2` Saturday. Hong Kong's line has the date
from which on the night opens at 17:00. In Osaka the last trade is made on the minute of the close, at
15:45 and at 6:00, so each part ends one minute later: with the exchange's own times that price would
be missing. Osaka trades on most of Japan's public holidays, too. Name them as days off all the same:
that trading counts for the next trading day.

Hong Kong has short days, too: the eves of Christmas, of New Year and of the Lunar New Year, until
12:30. Give each of them its hours (`session_corrections`), such as
`[20261224, "1700F-0300U0915-1230"]` and `[20261231, "1700F-0300U0915-1230"]`. Without them such a day's
close shows only with the next trading day's first bar, and on bars of five minutes it is the wrong one,
the price of 12:00 in place of 12:30. The week or the month that ends there closes with it, too.
For a Monday write `1700F3-0300F2U0915-1230`, and for dates before 20 July 2026 `1715` in place of `1700`.

With these lines every day and every week had the exchange's own prices in our test, from November 2025
to December 2026. For Hong Kong and Osaka it was so, too, where the run builds the chart of days, weeks
or months out of shorter bars. That was with the engine. The local server, `pineforge-backtest-mcp` 0.9.56, can't read a
date in the hours: where the days of a price file have dates alone, it counts each Monday a trading day
early with Hong Kong's line. Give it the hours of the years that you play, for today what stands behind `#20260720/`.

### Holidays and dates with hours of their own

`strategy_add_syminfo_session_holiday` lists a date as off, and
`strategy_add_syminfo_session_correction` gives a single date hours of its own.
A date with hours of its own is a trading date with exactly these hours, also
when it is listed as off. Trading on any other date that is off belongs to the
next trading date. So on a chart of weeks trading on a Friday off opens the next
week's bar, and on a chart of months trading on a month's last day, if it is off,
opens the next month's. A bar that opens in a break of the hours and trades behind it is such
trading, too, like the hourly one of 12:00 with `0900-1130U1230-1500`: where a day off has no
other, the day that begins with it opens at 9:00 on that date. So does one that trades there only
behind the break. A trading day that loses its morning opens with the first of its hours, too, as
recorded on TradingView, and `timeframe.change` turns on its first bar.

In a script's run that next trading date can be one that the usual hours leave out, such as a
Saturday behind a Friday off, if the run has rows of it inside the hours that are shorter than a
day. Then the two dates are one trading day, in the week and in the month of the Saturday. A live
run hears of the Saturday with its first row or trade. A requested week or month that it has given out
before the day off stays as it is, and the rows of the two dates are in none that it gives out. A
live chart of weeks or months has opened its next bar with the day off by then and counts both
dates into it. Hours with a night in front of the day, such as `1900-0745,0830-1320`, let both
dates go on into Monday's day instead, with or without named days: on TradingView one daily bar
runs from Friday's evening over such a Saturday to Monday's close. A list of all
trading days says it itself: give both dates one day there, from the Friday's opening to the
Saturday's close. With hours within one day, such as `0930-1600`, a date that this list lacks and
that trades is a day of its own.

A date off that trades behind its usual hours alone, such as the
evening of a holiday, is a trading date of its own, as on TradingView. A script's run takes
it so where its history has rows of that evening that are shorter than a day, and a live run
on a chart of days takes a later one so. On a chart within the day the requests of a live run
count a later one for the next trading date, so give it its hours there. Bars in minutes keep
the usual hours on a day off: with `0930-1600`
the last `"240"` bar of a day off ends at 16:00, as on any day, and a request shows
it on the chart bar that reaches 16:00. A daily or weekly bar stamped at midnight
carries only a date and can't show such trading. So where a listed day off did
trade, give it its hours, or hand in the list of all trading days. In a script's run the
exchange's own daily bars (`strategy_set_native_security_feed`) can say it as well: a day off
that trades is a trading date like the others if it has a bar of its own there and the next
trading date has one, too. A file that is cut by the clock, such as at 21:00 UTC, has a row for
every holiday with a short session. If the exchange joins that day with the next trading date, give
the next date its hours in `session_corrections`, with the holiday's in front of them, such as
`1700F2-1200F1,1700-1600` behind a Monday off: then a chart of days has one bar for both.
An exchange that joins a holiday with the next trading date, as many
do for futures, has one bar for both, and the holiday's trading belongs to that date. On hours
that open on the evening before a date, a chart of days or a shorter one reads bars so, too, that
are stamped at midnight, by the clock of any place, or at their closes: the run's shorter bars
show the holiday's session, and the exchange's bar opens at its first price. With another price,
as in a file from another source, the bar opens at the usual time, and the one before lasts up to
there. A week and a month count the holiday by its own date then, so neither ends ahead of the
last bar in front of it. With lookahead each of them shows from its first day on file on, or from
its own stamp if the file cuts it there. If you have named the day off, its trading belongs to the
next trading date. But a file can leave that trading out: the next bar opens at the first price of
its own session, and none closes with the day off. With lookahead a chart within the day shows such
a bar, and a week or a month that begins with it, from that session on, too. On a chart of days the
holiday's session has a bar of its own, and without lookahead the exchange's day shows with the
chart bar that ends it. A bar that is
stamped where it opens can hold the next date as well. It counts so unless it has the high and the
low of the first date alone, and a close and a volume that are nearer to those than to those of both
dates. On a chart of days the bar of a file from another source holds the rows for which the
distances of its four prices differ least. A file that ends with the day off doesn't tell the two
apart, so a longer file can give that day its own date. A run from daily bars that are stamped where
they open can't see such a holiday: with Friday, 4 July 2025, off, the bar that ends on Monday has the stamp of
Thursday's evening, as Friday's own bar would. Name the day off, or a week that the run makes from
such bars ends with Monday's price, and a month can do the same. So can a request for `"D"` without
lookahead on a chart that is run from weeks or months: it shows the last day that is over with the
chart bar, and by its stamp that is Monday's. The run warns of it once
(`weekday_without_bars_counted`), unless the chart bar closes with that very day.

Hours such as `1500-0500,0845-1345` put a night in front of each date, on the evening before
it, and a Monday's on Friday's evening. A market can trade the night in front of a day off. Then
it counts for the next day that trades, and this day opens there. The run's own bars show it,
those shorter than a day by where they lie and longer ones by their stamps, and in a run over
history also to the bars ahead of it. Hours of the date's own can say it, too, if they name that
evening with an `F`, as in the last example below. Without either the next day opens on the
evening right before its own date, though nobody trades on a day off, as recorded on
TradingView. So it does behind a day off where the bars are stamped at midnight, and a live run
goes by the usual hours until the first bar of that night comes. A Saturday with hours of its
own is a date like the others here: Monday opens on its evening. In a script's run rows shorter
than a day show such a night also where no list names the day off, and the chart's bars that the
run joins from them count it as a request does: for the next day that trades. The exchange's
own weekly and monthly bars show it as well, since no two of them share a week or a month.
A daily bar of its own doesn't: only the next bar could tell for which date it stands, so
the hours date it. Name the days off to such a run. If a Friday was off, a week that the run
makes from such bars can else end with Monday's bar and show its price too early, and so can a
month. The run warns of it once (`weekday_without_bars_counted`). In a file of days beside a
chart of weeks or months the prices can tell: a week closes with its last day and opens with
its first one. Where that tells nothing, or the two files' prices differ, the bar goes with the
later week or month, so none shows a price from behind its end. A requested month that ends
inside a week goes by the hours there and can show the price of the next one's first day. The
run warns of both once, too. Beside the exchange's own daily bars the month ends right where
the week is stamped at midnight of that first day: that stamp says that the weekday before it
was off.

A holiday that trades on such hours by night and by day, without a word to the run, belongs to the
next date, too, if the exchange's daily bar of that date opens at its first price. With another
price the Friday in front of such a Monday counts for the next week.

Without any named day off, a run on hours with a night in front of the day counts for `"2D"`
and `"3D"` only the weekdays that have bars by day. The night in front of a day off belongs to
the next date with bars by day, also where that is a Saturday, which goes on into Monday. An
entry in `session_corrections` can give the first night of the data to a later date, and then no
weekday between the two counts. Behind its history a live run counts each weekday of the hours:
on an evening nothing tells it whether the next one is off. Name the days off, and a weekday
that is missing and isn't among them, such as one lost to a storm, counts, as on TradingView.

A chart of weeks or months that the run joins from shorter bars opens each bar on its first
weekday, also if no bar came on it, and a trade at that opening has the weekday's date. Name
the days off, and the bar opens on its first trading day. A run that was told no day off warns
once (`weekday_without_bars_counted`). `time("W")` gives that weekday there, too, while a
requested week has the time of its first day with trading. With the days off named, or beside
the exchange's own daily bars (`strategy_set_native_security_feed`), both give that day.

On hours over midnight a chart of weeks or months can show a price too early beside the exchange's
own weeks or months, whether the run joins this chart or gets it as a file. Where a day off that
nobody told ends a week, a request for `"W"` without lookahead can have the close of the next one,
and so can `"M"` with a month. Name every day off, and make the chart from daily bars of whole
sessions. Made from shorter bars, such as 15-minute ones, the last week or month in front of a long
break can still show the next one's close. So can nearly every week behind one that was wholly off,
if the days off are named and the chart comes in as a file of weeks that another place's midnight
cuts, such as New York's for a market in East Asia: hand in weeks of whole sessions there. Nothing
warns of these two.

On any other chart a requested week or month opens with its first day that has a bar, and beside the
exchange's own daily bars so do `time("W")` and `time("M")`. On TradingView it opens on a weekday
that had no trading if TradingView itself doesn't know that day as a holiday, such as a day lost to a
storm. Only this opening time differs (`time` in the request, or those two calls), not a price.

Where a market opens on Sunday evening, a file with days from midnight to midnight has a short
day for that Sunday. A chart of weeks that the run joins from such days counts it for the week
that ends there, as 1.16.0 did. A requested week counts it for the one that begins (@ref mtf).
Hand in days that are stamped at their openings, and it lies in the new one on the chart as well.

Hours with a night open on the evening before their date, and that evening is part of
the date from its first bar on. On a market with the usual hours `1800-1700`, a date
with the hours `1700-1700` begins at 17:00, for `time("D")`, `time_tradingday`,
`timeframe.change("D")` and every request.

Hours with a night in front of the day, such as `1900-0745,0830-1320:23456`, put the
night of a Monday on Friday's evening. So write the hours as TradingView has them for the
symbol, not as the exchange prints them: `1900-0745U0830-1320` for corn, wheat and soybeans,
whose bars count on from the night into the day. Without the break, `1900-1320:23456` puts that night
on Sunday's evening. If a market with such a break trades it on Sunday's evening
instead, the bars show it: those shorter than a day by where they lie, the exchange's own
daily bars by their stamps. The list of all trading days (`symbol_calendar_days`) says it,
too. A daily, weekly or monthly bar stamped at midnight carries only a date, so a chart that
the run joins from such bars goes by the list. Then `time()`, `time_close()` and the time of
a requested bar give Sunday's evening, for a day, several days, a week and a month. Where the
data have no bar of that night, the market's other Mondays tell on which evening it trades. A
live run whose history has none of them takes the first one that comes. A week or a month that
the run joins from the exchange's daily bars goes by the Mondays in front of it alone, live and
over history alike.
Inside a request of another symbol it is the same, by the bars of that symbol. A chart whose days
are stamped at midnight or at their closes doesn't show the evening of its own Mondays. There a
request for another symbol with lookahead goes by the bars of that one, if it trades in the night
of these hours and by day, too.

Bars in minutes count from the day's own opening there. On a day with the hours
`1100-1600`, `time("240")` gives 11:00 and then 15:00, and `time_close("240")`
gives 15:00 and 16:00. So count `timeframe.change("240")`, requested bars, and
the bars of a chart that the run joins from shorter ones.

These hours say which bars may be missing. A bar that comes beside them, where the
usual hours trade, is taken, in a run over history and in a live one. The magnifier
walks through it, and so does a run that calculates at every tick. A daily bar
of such a date may carry the opening of its own hours or the usual one. One thing
is different in a live run on a chart longer than its input: a bar of the chart that
these hours cut short is calculated at the cut, and what still comes for it is in no
bar of the chart (*The end of a chart's bar in a live run* in
[Native engine](@ref native_engine)). The run warning `bars_in_no_chart_bar` names the
first such bar (@ref report_schema).

A chart can have a few bars behind the close of a day that ends early, while the
usual hours still run. As recorded on TradingView, such a bar belongs to no day:
`time("D")`, `time_close("D")` and `time_tradingday` are `na` there, and
`timeframe.change("D")` is false on it and on the first bar of the next day.
Periods of two or more days, such as `"2D"`, go on over it. The bar has its full
length: a `"60"` bar from 15:30 on ends at 16:30, not at the usual close of 16:00.

What a requested bar holds of the bars behind the close depends on its length, as
recorded on TradingView for two shares that closed at 13:00. The chart bar that
reaches the close ends every requested bar that opened before it, a day and a week as
well as those within the day. One of whole hours holds every bar of its hours: the
`"60"` bar of 12:30 has the prices up to 13:30, and later ones follow, each over at
the end of its hours. So do bars of 15 minutes, and shorter ones go with them. A day, a
week, a month and a bar of any other length, such as `"30"`, `"45"` or `"90"`, hold
only bars that open before the close, and no `"30"`, `"45"` or `"90"` bar follows that
day. Where the chart's own bar goes on behind the close and the run has no finer
bars, a longer request takes it whole.

Both shares had regular hours in one piece within one date. With hours over midnight a bar
of whole hours holds the later bars of its hours only with lookahead. Without it the chart
bar that reaches the close ends it as well, as recorded on TradingView for two futures and
ten early closes, and the rest of its hours is in no bar. The bars of whole hours behind
that follow, and the last bar of the day ends the last of them. A live run can't know that
bar, nor can one whose data end with it. There the last of them ends with its hours or with
the next day's first bar. By the same ground it is so with a break or with a night apart, and
on a chart with `session_kind` `extended`, where each bar belongs to its day (@ref mtf).

For a request shorter than the chart's timeframe the chart bar decides. One that opens
before the close reads only bars that open before it, and its array holds no others.
One that opens behind the close has its own. For a request inside another one the bar of
that one stands for the chart bar: a `"D"` inside a `"60"` ends at the early close on
every chart, and a `"15"` there reads only bars from before it.

A bar stamped at the close itself is the print there if no other bar follows it before
the next session, as at the usual close (@ref mtf), and if the day before ended with one
or the feed has announced such prints (@ref streaming). Otherwise it is trading behind
the close like any other. The print belongs to the day that ends, on every chart, and to
its week and its month. A bar of whole hours holds it like every other bar of its hours,
such as the `"60"` bar of 12:30. One of `"30"`, `"45"` or `"90"` has it only where the
chart's own bar does. A live run can't know whether another bar comes, and takes this
one.

All of this holds whether the date has hours of its own or the list of all trading days
(`symbol_calendar_days`, see @ref live_surface) names the close. In a live run both say that
no bar is missing outside the date's trading. Only hours of its own also cut the chart's bar
there. With the list alone it follows the usual hours. A date that the hours leave out, such
as a Saturday beside `0900-1500:23456`, has no usual hours. What comes behind the close that
the run gives it lies outside the hours, as behind the usual close of any other day.

If a day opens at another time and only the list of all trading days
(`symbol_calendar_days`) says so, the bars of a chart that the run joins from shorter
ones count from the usual opening on it. A live run takes the bars of a listed day as they
come, also ahead of the usual opening, and a bar that is missing between two of them stops it
as on any other day. One of the chart's bars can open ahead of the listed hours. If it trades
inside them, it counts for that date all the same, with all of its rows, in a requested day,
week or month, and `timeframe.change`, `time` and `time_close` of several days, a week or a
month begin with it. So does a chart's bar of a day whose night doesn't trade: it opens on the
evening before, while the list opens its date with the day part. On such a bar `time("D")`
is the usual opening, or `na` if the bar opens outside the usual hours as well. Give such a
day its hours in `session_corrections`, too. The report of a run names the first such day
(`chart_bars_from_usual_opening`, see @ref report_schema). Where the list opens a day before
its usual hours do, in the pause behind the last close, that day opens there, also behind a
day off.

One example each, for a market whose Monday begins on Friday evening. `F` and a
number after a time count the days before the trading date:

- A Monday that is off has the hours `1730F3-0715F2`. It is a trading date, and
  it ends on Saturday at 07:15.
- A Monday is only off. If the Friday evening before it trades, it belongs to the Tuesday,
  and `time("D")` names Friday 17:30 until Tuesday's session ends. If not, Tuesday opens on
  Monday at 17:30.
- The Tuesday behind that Monday closes early, so it has hours of its own. Without an
  `F` they put its night on Monday evening. Where Friday's trades, name it:
  `1730F4-0715F3,0845-1230`. Bars on another evening than the one that the text
  names lie outside that date's hours, and no requested day holds them.

`time()` and `time_close()` can name another bar, with `bars_back` below zero or
with `timeframe_bars_back`. On an intraday or a daily chart whose data lack bars, a
run that lists a date as off counts the missing bars, too, by the usual hours and
the listed dates. So list every holiday and every short day: a date that no list
names has the usual hours. A run that lists all of its trading days counts them the
same way. Without either, only later bars are counted so, inside one trading day or
on a market that never closes. `bars_back` above zero reads the bars of the data
alone. Behind its warmup a live run knows only the bar right before the one at work;
further back it goes by the usual hours.

A step of several days counts trading days, whatever the chart's timeframe:
`time("3D", timeframe_bars_back = 1)` goes three of them back from the bar's own day and
names the opening of the counted period that holds the day it comes to. That is the period
before, except where a year ends in between: its last period can be shorter, and then the step
can go past it. On a chart of weeks `time("1D", timeframe_bars_back = 1)` is the trading day in
front of the week's first one.

The bundled runners take both lists, as `"session_holidays": [20250704]` and
`"session_corrections": [[20250703, "0930-1300"]]`: in the chart's `--syminfo`
file, in a symbol's `syminfo` of the `--symbol-feeds` index, and in the
`runtime_overrides` of `scripts/run_strategy.py`. A date whose hours are the word `DAYOFF` is a day
off, as if it stood in `session_holidays`: `[20250109, "DAYOFF"]`. TradingView's own list of single
days writes it so. Hand in both lists together: a date that trades for a part of its hours stands in
both of TradingView's lists, and with the days off alone it counts as closed, so a week can end one
bar early. With the short days alone every other weekday counts as a trading day, so a week that ends
with a day off shows one bar late.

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
complete on that date. Two can wait at the very end of the data. On a chart made of the
market's own bars of several days, such as `2D`, it is a period that ends with the last bar:
such a bar doesn't show on which day it ends. In a market that trades from Sunday to
Thursday, such as Riyadh's shares, it is the last week on file: in our test with 2.0.2 the
data's last Thursday still showed the week before, on charts of an hour and of a day.

With a list of trading days (`session_holidays`, `session_corrections`) the list
says when a day ends: the days that it names at their own close, all others at
the usual one. Where the chart's bars stop before that, the value comes with the
first bar of the next trading day. Without a list the type of the symbol says
whether an early end completes a requested bar: no for `forex`, `cfd` and
`crypto`, yes for every other type, whose value comes with the day's last bar.
The type decides only where the hours have a close. With hours such as
`1700-1700` a day ends where the next one opens, and there every requested bar
waits for the chart bar that reaches its end, or for the first one behind it. Of
several days, as in `2D`, a weekday without a bar counts there, too.
Nor does the type decide for a day, a week or a month where a night of its own opens
the day, as in `1500-0500,0845-1346`. There the last whole chart bar before the close
ends the day, on a chart of 15 minutes the one of 13:30. A day without this bar gives
its value with the first bar of the next trading day, as on TradingView.
The run warning `request_ended_next_day` counts the days whose value came with the
next day's first bar, and names the first of them.

A run can be given all of its trading days instead (`symbol_calendar_days`, see
@ref live_surface). They follow the same rule: a day, several days, a week or a
month ends with the last listed day in it, at that day's close. A listed day that
begins with trading on a date that is off takes it into its own week and month, also
on a chart that the run joins from smaller bars. The first listed day counts as the
first trading day of its week and its month. So begin the list a year before the data,
with every trading day and no day off in it: a trading day that the list leaves out counts
as a day off. For the time before a market began, name the days on which it would have
traded. If the data begin ahead of the list, the first week, month or quarter can come out
wrong, also with a price that is still to come. The report says so where the run can see it
(`listed_days_begin_late`, see @ref report_schema). Dates after the last listed day have the
usual hours. Bars of several
days, such as `2D`, count on with them from that day, and up to the first listed day
they count with the usual hours, too. A chart of such bars that the run joins from daily
ones opens each day where the list does, wherever the file stamps it.

Where the data begin counts, too. If those of an intraday chart begin on the evening
of the first trading date of a week, a month, a quarter or a year and have no bar of
that date, the run takes the date for a day off and shows the requested period as a
whole one. If that day did trade, hand in the list of trading days, or let the data
begin a day earlier. The period then reads `na` until the next one.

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
