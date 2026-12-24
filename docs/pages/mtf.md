# Multi-Timeframe (MTF) {#mtf}

@tableofcontents

PineForge exposes two distinct multi-timeframe surfaces. They look
similar from Pine but resolve through completely different runtime
paths, and they have different rules:

| Surface | Pine call | Direction | Bars source |
| --- | --- | --- | --- |
| **Upward (HTF)** | `request.security(sym, "60", expr)` | target TF **coarser** than input | aggregated from input or auxiliary feed bars |
| **Downward (LTF)** | `request.security_lower_tf(sym, "1", expr)` | target TF **finer** than the chart, or the chart's own | the **handed-in bars** inside each chart bar, in order (empty array if none): for the chart symbol input or auxiliary feed bars, for another symbol its installed feed bars |
| **Another symbol** | `request.security("TVC:DXY", "15", expr)` | any TF | **the other symbol's own bars**, installed before the run |

For the chart symbol, the array holds input or auxiliary bars, as they are or
joined to the requested timeframe. For another symbol, the host installs that
symbol's bars at the requested timeframe. A bar belongs to the chart bar in which
it closes, even if it opens earlier.

The engine makes no bars up. When nobody handed in bars of the requested
timeframe or finer, `request.security` reads `na` and `request.security_lower_tf`
gives an empty array, as on TradingView where it has no such bars. The run goes on
and names each such request once in the warning `request_bars_not_loaded`, with the
symbol, the timeframe and how to hand the bars in. This holds whichever way the bars
come in, also for a chart fed by its own bars alone and for a timeframe chosen
during the run. To hand finer bars in, give them as the run's input or as an
auxiliary feed beside the chart's bars.

**Limit.** A run attaches at most two auxiliary request feeds: the one set through
`BacktestEngine::set_aux_security_feed` (C export `strategy_set_aux_security_feed`, or
`strategy_set_aux_security_feed_borrowed_v1` to lend the bars instead of copying them) and,
beside it, one strictly finer feed that divides it (C export
`strategy_set_aux_security_finer_feed`) — a 5-second feed alongside a 1-minute feed. The
second serves the requests finer than the first feed and a whole multiple of its own
timeframe. A request finer than every attached feed has no loaded bars
([#1111](https://github.com/pineforge-4pass/pineforge-engine/issues/1111), [#1108](https://github.com/pineforge-4pass/pineforge-engine/issues/1108)).

These feeds are cut by the chart's own bars, so the run needs those bars: as its
input, or, where its input is finer than the chart, through
`strategy_set_chart_bars`. The orders are then filled on the finer input, while
the requests read the feeds. Without the chart's bars the run is refused. The first
feed divides the chart's timeframe, or a day on a chart of months. A live run refuses the
feeds at its beginning: nothing could bring it their later bars.

For the upward path and the chart-aggregation rules, see also
@ref timeframes.

A `request.security` of a timeframe finer than the chart's reads one of the
requested bars that close in the chart bar: with lookahead on the one at the chart
bar's opening, with lookahead off the last. So on a 60-minute chart a `"45"` request
with lookahead off reads the bar from 0:00 to 0:45 on the first chart bar of the day,
and the one from 0:45 to 1:30 on the second. Where no requested bar holds the
opening, lookahead on keeps the last one before it, or `na` when there is none. The
requested history takes every bar, so `expr[1]` with lookahead on is the last
requested bar of the chart bar before. This holds whichever way the finer bars come
in: as the run's own input, from an auxiliary feed, as bars of that timeframe or live.
It holds for a timeframe that the script works out while it runs, too. With gaps on each
requested bar shows on one chart bar alone: where no requested bar holds the opening and
the chart bar before has already shown the last one before it, the request reads `na`.

Bars handed in for just such a finer timeframe (`strategy_set_native_security_feed`)
serve every `request.security` for it, also one whose timeframe the script works out
while it runs. An array needs the finer bars as the run's input or from an auxiliary
feed. Without those it is empty, and the run warns (`request_bars_not_loaded`).

With lookahead on, a `request.security` of a timeframe longer than the chart's gives
the final value of its period on every chart bar that opens in the period, from the
first one on. With gaps on only the first of them has the value and the others read
`na`. This holds whichever way the bars come in, and on Heikin-Ashi bars. A live run
knows only the rows that have arrived, so a live chart bar reads the period up to its
own end. Where a script with `calc_on_every_tick` calculates before that end, it reads
the period up to the newest trade, and a finer requested bar, too. A period that opens
inside a chart bar, as a month can inside a week, is read from the next chart bar on,
there as well.

Such a month still opens with its first trading day, as recorded on TradingView: on a
chart of weeks `time` in a `"M"` request for October 2024 is the opening of Tuesday, the
1st, with lookahead on or off, and `time("M")` gives the same. So does a week or a month
on a chart of several days. If the run joins the chart from daily or shorter bars, these
name the day. If it is given the long bars themselves, the hours do, since such a bar
doesn't show that a day inside it was off. So list the days off (`session_holidays`).
Without the list, on a chart made of `2D` bars, a week behind a Monday off opens on that
Monday, four or five times a year for a US stock. The prices of such a week or month are
those of whole chart bars, unless you hand in finer bars as an auxiliary feed or the
exchange's own bars of that timeframe or of a day (`strategy_set_native_security_feed`).

A `request.security` of the chart's own symbol and timeframe, also with an empty text
for the timeframe, gives the chart's own bars: over history each chart bar reads
itself, with lookahead on or off. The rows that the chart's bars are cut from and the
bars of an auxiliary feed don't change it. Where `strategy_set_chart_bars` hands the
chart's bars in, the request has those. Bars installed for this timeframe with
`strategy_set_native_security_feed` go first. Without lookahead two of them that lie in one
chart bar are one bar, such as a Saturday's and Monday's where the run isn't told of the
Saturday, and a chart bar between two of them, such as a stray Sunday's, still reads itself.

Such bars of the exchange can end before the chart does. From there on the chart's own
bars tell the days, weeks and months, and they alone make the week and the month in
which the exchange's daily bars end. The `time` of that week or month is its opening,
whatever stamp those daily bars carry, unless the run has a list of all trading days
(`symbol_calendar_days`). They can also begin after the chart, and within the
day single ones can be missing. In place of all these a request of the chart's own
timeframe has the chart bars themselves, and a shorter one bars of the run's rows. Within
the day a bar counts as missing if others open at the same time on some other day: a file
of the regular hours lacks no early bar. A day, a week or a month without a bar between two
others isn't missing for a shorter request. The bar before it lasts up to the next one, as
that of a holiday which the exchange joins with the day behind it. Where no rows of the run
divide the requested timeframe, the request keeps its last value.

They can also go on behind the chart's end. With lookahead on, the week and the month in
which the chart ends then hold those later days, too, as recorded on TradingView.

Between two chart bars they can have a day, a week or a month in which the chart has no bar,
as while a share is halted. It is a bar of a longer request all the same. As recorded on
TradingView for days, the first chart bar behind the halt shows the last of them, and
`bar_index` has counted each. With lookahead on that chart bar shows its own day, and the
others lie before it.

Beside a chart of shorter bars each bar of the exchange counts from the opening of its session,
whatever stamp it carries. At midnight that is the session of its date, inside the hours
the one that holds the stamp, and between two sessions the one that opens next: with the
hours `1800-1700` a daily bar stamped at 17:00 is that of the day which opens at 18:00.
On a chart that is run from daily bars it belongs to the same date, and it takes the stamp
that the run's bar of this date has. A week or a month takes that of its first date. Hours
such as `1700-1700` leave no close between two days. There a daily bar stamped at 18:00 lasts
from 18:00 to 18:00, and its date is still that of the hours that hold its stamp. So Friday's
bar ends with Friday, and the trading of a Sunday from 17:00 on belongs to Monday's.

A file can also stamp its bars on the evening before, inside that evening's own hours, as at
18:00 beside `0400-2000`. Its bars for Mondays show it, since they lie on Sundays. Every stamp
at that time stands for the next day then, one behind the hours as well, on a date that trades
there by the run's lists: in the evening alone or longer than usual. In a file of a few days
without a Sunday's bar those of other dates tell it if they lie behind the hours. Inside the
hours nothing tells it there, and the bars count for the dates of their stamps: give such a
file its bars at the opening or at midnight.

On a chart within the day such a bar can be stamped behind the first bars of its day, like
09:30 beside `0400-2000`. It holds the whole day, but it shows this stamp as its `time`, and
with lookahead on it shows from the first chart bar that opens then or later. Until then the
one before it stays, as recorded on TradingView. On the first day of the data there is none,
and the request reads `na` until then. Several days, a week or a month show from the stamp of
their first day. On an `extended` chart a week can begin with dates that trade late alone. The
exchange has no bar for them, so its week shows from the first date that it has. In a run that
is given its `regular_hours`, these say it instead. A stamp
where a later part of the hours opens, like 08:45 beside `1500-0500,0845-1345`, moves
nothing: that day opens with its evening.

A chart of several days, of weeks or of months goes by such stamps in every run: a finer
request with lookahead shows the last bar that isn't stamped behind the chart bar's own
opening. So a week stamped at 09:30 shows Monday's day, and one that opens at 04:00 shows the
last day before it.

With those bars handed in and no auxiliary feed, a request of a longer timeframe that
whole chart bars fill is put together from them as well, such as `"240"` on a 60-minute
chart or `"W"` on a daily one. The run's input only says how the prices moved inside the
chart bars. Beside an auxiliary feed a chart of days still gives several days, a week and a
month its own prices: `"2D"` closes with the day's close, as recorded on TradingView, and not
with the feed's last bar.

A chart bar for which the run holds no finer bar counts as one bar itself in every
request of a longer timeframe, on Heikin-Ashi bars too: beside an auxiliary feed, and
with the bar magnifier on also where `strategy_set_chart_bars` hands it in. A finer
request has no bar there.

A request can be longer than the chart's timeframe and no multiple of it, such
as `"90"` on a 60-minute chart. Its periods can end inside a chart bar, so they
are built from rows that are finer than the chart and divide the request (the
run's input or an auxiliary feed), or read from a feed installed for that
timeframe. With lookahead off, a chart bar sees the last period that has ended by
the chart bar's end. With lookahead on, it sees the period that holds the chart
bar's start, which a live chart bar knows up to its own end. With trading hours,
the periods begin anew at each day's first bar, and the short last one ends with
the day. Without such rows the periods are put together from whole chart bars: a chart
bar belongs to the period in which it opens, and the chart bar that reaches the
period's end completes it. The request, fixed or chosen during the run, then adds the
warning `request_timeframe_not_multiple`. Where an auxiliary feed covers only part of
the chart, a chart bar outside it counts whole.

A month ends inside a week in the same way, and so does `"14D"`. On a chart of several days,
weeks or months such a request ends with its own last day too, where the run has bars finer
than the chart's. On the chart's own bars alone it can't: there a month takes each week that
opens in it, up to that week's close, and the run adds the same warning. For the usual
`request.security(syminfo.tickerid, "1M", close[1], lookahead = barmerge.lookahead_on)` on a
chart of weeks, hand in daily bars as an auxiliary feed, or let the run join the weeks from
daily or shorter bars. The exchange's own daily bars on file
(`strategy_set_native_security_feed`) give a month its prices as well, but not several days:
these are still counted from whole weeks, with the warning.

As recorded on TradingView, a `"7D"` request on a chart of weeks is read as a longer
timeframe: with lookahead on, a week sees the seven trading dates that hold its start. It sees
them to their end, and so it does `"5D"` in a week with a day off, where these go on behind the
week. The run needs the days for that. On weekly bars alone `"7D"` reads each week's bar, from
the second one on, with the warning.

A daily row stamped at 00:00 UTC carries only a date. A requested week or month goes by
that date. A request for several days counts the row for the day that trades at that
moment. West of UTC this can be the day before, as on a market round the clock in New
York. There the requested periods are one date off against `time("2D")` on the chart.
Stamp such rows with the opening of the exchange's own day, and both agree.

A daily, weekly or monthly bar stamped at a close of hours in one stretch that open again on
the same date counts for the session that opens next. With the hours `1800-1700` one stamped
at 17:00 is that of the day which opens at 18:00: for its `time_close`, in every request, and
on a chart of several days, weeks or months that the run joins from such days. A share's bar
stamped at 16:00 is that of the day which ends there. (One of the exchange beside a chart of shorter
bars is that of the next day, as said above: stamp such bars at their opening.) So Friday's doesn't make the Saturday
behind it count in several days, and a Saturday that trades counts by its own bar, in its own
month. The bar of such a day ends at its stamp: where the data stop on a Thursday, a requested
week isn't over, as with the same days stamped at 09:30. A request for several days on a chart
of such single days, `time` and `timeframe.change` count each bar for the next date that trades,
Friday's for Monday.

On a chart that the run joins from daily bars their stamps never change which dates stand
together in a bar: it holds the same ones as with each day stamped at its opening, and so does
every request on it. A file with a bar stamped at Friday's close stamps each day where it ends,
also beside hours that open again on the same evening. A day in it that closes early counts like
every other one, whether or not the run is told of it.

Two kinds of files look like another one, stamp for stamp. On a market round the clock a day ends
where the next one opens, and the run takes each stamp for an opening: a file that stamps each day
at its end is read one date late. Beside a night and a day part, such as `1500-0500,0845-1345`, it
takes a stamp at 13:45 for the end of that day: a file that stamps each day at the close of the one
before, Monday's at Friday's, is read one date early. A file with each day stamped at its opening is
always read right.

Inside a request every word of the time and of the session speaks of the
requested bar, not of the chart's bar: `time`, `time_close`, `hour`,
`time_tradingday`, `timeframe.period`, `timeframe.change()`, `session.ismarket`,
`session.isfirstbar` and the others. This holds for every symbol and every timeframe,
also for the chart's own, also with lookahead on, and also on a chart with bars
outside the regular hours. On bars of several days, of weeks or of months, on the chart
as in a request, `time_tradingday` names the last trading day of the bar, as recorded on
TradingView: on a weekly bar that is a Friday in most weeks. A bar that isn't over
yet has the last one that the hours and the run's lists give it.

A text of trading hours can carry letters. `U` joins two windows of one day. `F`
behind a time puts it on the day before, `F4` four days before. `E1000-1205` behind a
window gives the window with its extended hours, and `A0900` the time from which its
bars are counted. A comma begins a new count.

Many markets print a last price in the minute behind their close. A window that ends
after this minute, such as `0845-1346`, has a bar of its own for it at 13:45. Written
as extended hours, `0845-1345E0845-1346`, the minute belongs to the bar before it.
Then the last bar of the day closes at that price on every timeframe, as recorded on
TradingView, and an array ends with it. If your data have a row of their own for the
minute, the run joins it to that bar when it begins, in the chart's data and in a feed
beside them. Another symbol's bars stay as you hand them in, so join such a row there
yourself. A live run has the trades of the minute in that bar. It takes no bar of its
own for it, so push the day's last bar with the closing price in it.

Windows joined by `U` share one grid, and the break between them counts. So a
requested bar can open in the break and trade only behind it. With an extended
close before the break, `time_close` ends such a bar at that close, together with
the bar before it: on `1000-1200E1000-1205U1245-1500` the `"60"` bars of 11:00 and
of 12:00 both end at 12:05. With lookahead off, the chart bar that reaches this end
shows the later one, with all of its trades. A stream shows it after the break,
when these trades have arrived.

Without an extended close the bar in front of such a break keeps its full length: on
`1830F-0316U1015-1431` the `"15"` bar of 03:15 ends at 03:30, and only that of 14:30
ends with the day, at 14:31. The hours of a date can go back over a holiday that
trades, as `1830F4-0316F3U1015F-1431FU1830F-0316U1015-1431` do. Then the holiday's bar
of 14:30 is in front of a break, too, and `time_close` ends it at 14:45. The requested
`"240"` bar of 14:30 ends at 18:30 there, so it comes with the first bar of the
evening.

Elsewhere `time_close` is the end of the bar's last trading, on the chart and in a request
alike. On a day that the run lists with hours of its own that is the end of those
hours: with hours to 13:00 the `"60"` bar of 12:30 ends at 13:00. The other days
keep the usual end.

The bars within a day have one grid for the chart, a request, `time`, `time_close`
and `timeframe.change`: elapsed time from the day's opening, straight over a change
of the clock, and the last bar ends at the next opening. With `24x7` or without
hours a day opens at midnight of the symbol's time zone. So the day on which the
clock goes forward ends with a `"240"` bar of three hours, and the day on which it
goes back with one of an hour.

Inside a request the clock words and the `session` flags speak of the requested bar,
with lookahead on or off and whatever hours the chart has. So `session.isfirstbar`
in a `"240"` request with lookahead is true on every chart bar of the day's first
four hours. With lookahead off it turns true when that requested bar ends and stays
true until the next one ends.

A request inside the expression of another one runs as on a chart of the outer
timeframe, which may also be finer than the run's chart. Without a timeframe it takes
the outer one's, and a lower-timeframe array holds the bars of the outer bar. With
lookahead on, it shows the bar in which the outer bar opens: a `"15"` request inside a
`"60"` one gives the hour's first quarter, and `close[1]` there is the last quarter of
the hour before. It reads the run's input if those bars divide it, else the first
auxiliary feed, else the second, with lookahead on too. In a stream it reads the input
alone.

In a stream the inner request gives for an outer bar that is over what a backtest
gives, also when rows are missing or the run begins inside that bar. With lookahead
on, a bar that is not over yet shows the rows so far. On single trades an inner request
with lookahead counts every trade. One without it, and an array, takes a row when it is
over; an outer bar that still runs shows that row from the next trade on.

The outer request, the inner one or both can be of another symbol. The outer bar
decides then too: without lookahead the inner request shows the last of its bars that
closed by the outer bar's close, with lookahead the last one that opened by its
opening. A feed is looked up by the symbol and the timeframe of the inner request, so
the host installs that one as well. A request of the chart's symbol inside one of
another symbol reads the chart's own rows by the chart's hours. All of this holds for an
outer request that is known only during the run as well, and for more than two requests
one inside the other. A bar of another symbol is calculated as the chart bar opens, so it
needs a run over history.

## Another symbol's bars

A `request.security` of **another** symbol reads that symbol's own bars; no
aggregation of the chart can produce them. The host installs them before the
run, keyed by the symbol string and by the timeframe, each bar with its own
close. Letter case never matters in a symbol's name: a request finds the bars
under the exact string the script passes or, without such a key, under the one
installed key equal to it when letter case is ignored. A bare ticker with no key
of its own is found under the one key of that ticker whose `pro_name` fact is the
key itself (`strategy_set_symbol_facts(s, key, "pro_name", key)`; two such keys of
one ticker refuse the request):

```c
strategy_set_symbol_feed(s, "TVC:DXY", "15", bars, close_ms, n);   /* PINEFORGE_HAS_SYMBOL_FEED_V1 */
strategy_set_symbol_facts(s, "TVC:DXY", "type", "index");           /* PINEFORGE_HAS_SYMBOL_FACTS_V1 */
```

Inside the request `syminfo.tickerid` is the string the script passes.
`syminfo.prefix` is what stands before the first colon of its symbol and
`syminfo.ticker` what stands behind it: `SYN` and `LISTING` for `SYN:LISTING`
and for `={"session":"extended","symbol":"SYN:LISTING"}`.

A chart bar within the day reads the other symbol up to the end that the chart's hours
give it. One that opens off their grid counts there as the bar in whose time it opens.
With `0930-1600` an hourly bar of 10:00 reads what has closed by 10:30 or, with
lookahead on, the bar that opened at 09:30, and an array misses the bars between 10:30
and 11:00. Give such a chart hours that begin where its bars do, such as `1000-1600`.

For such a request a day that closes early ends its last chart bar at the close, whether the date has hours
of its own or the list of all trading days names that close. The bar shows what has closed
by then, a value and an array alike, and what the other symbol trades behind the close
comes in no array. So it is recorded on TradingView: on a day until 13:00 the hourly bar
of 12:30 shows the `"15"` bar that closes at 13:00, and an array of `"5"` has six elements.
A chart bar of days, weeks or months ends with its last day in the same way, where the list,
`session_holidays` or `session_corrections` tells which day that is and when it closes. Told
by none of them, the bar lasts to its usual end: beside a Friday off that nobody told, a chart
bar of a week shows what the other symbol closed on that Friday. Only a chart bar of several
days that the run joins from shorter ones ends by its bars, with the last date that has one,
once a later bar shows that the days behind it had none.

Pass the requested symbol's local hours as its `session` and their kind beside them:

```c
strategy_set_symbol_facts(s, key, "timezone", "America/New_York");
strategy_set_symbol_facts(s, key, "session", "1700-1600");
strategy_set_symbol_facts(s, key, "session_kind", "regular");
```

Here `syminfo.session` reads `regular`, while the daily VWAP restarts at
17:00 local time, including across daylight saving changes. `session`
accepts the same hours as the chart, for example `0930-1600:23456` or
`24x7`, and refuses any other text. Without hours the symbol's day starts at
local midnight, and a request of minutes or hours that reads
`session.ismarket` or another `session` flag stops the run and names the
symbol (`symbol_metadata_rejected`). A missing kind reads empty. Neither value
comes from the chart.

On the chart, set hours with `strategy_set_syminfo_session` and the kind
with `strategy_set_syminfo_string(s, "session_kind", "extended")`.
For `extended`, set the hours to cover the chart's full session, including
the bars before and after regular hours. The engine then knows the regular
hours only if you give them, as below; without them `"regular"` given to
`time()` or `time_close()` lets every bar through, and every bar counts in a
requested day, week or month. The default is `regular`.
Set `extended` whenever the chart includes bars before the open or after the
close. On a `regular` chart within the day such a bar is in no requested day, week
or month: each of these ends with the last bar that opens inside the hours. A chart
bar that the run joins can go on behind the close, as one of four hours from 13:30 on
does with `0930-1600`. It keeps all of its bars, and the requested day ends with the
last one of them before the close. At the usual close a chart bar that you hand in counts
whole, and so does one without finer bars.
A chart of days, weeks or months that the run joins from shorter bars
leaves such bars out, too, so it has the bars that a request shows. It goes by the clock
on every date: one that closes early, has other hours of its own or isn't named by the
hours keeps its bars inside the usual ones. The run says how many bars it left out
(`bars_outside_named_hours`). With `extended` it takes every bar, and so it does on hours
with a night apart from the day, such as `1500-0500,0845-1345`.

A date that trades behind its hours alone, such as the evening of a holiday, keeps these
bars, also if the run lists it as a day off. Such an evening is that date's own trading: a
requested day, week or month takes it, and is over with the last of its bars. For several
days, such as `2D`, it is no date, whether the run lists it as a day off or not: they count
the dates around it, and on a chart within the day they leave the evening out. A chart of
days or longer has a bar for it, and an `extended` one without `regular_hours` counts every
bar: there several days have the evening with the next trading date. If the data begin with
such an evening, its date counts unless the run lists it as a day off, since nothing else
tells what traded before it. One thing is different in a live run on a chart within the day
that lists the date as a day off: there the requests count a new evening for the next
trading date. With hours of its own in
`session_corrections` such a date is a trading day like any other, also if it is listed as a
day off: the requests count the evening for the date itself, and several days count the date.

A bar that opens exactly at the close of a day is the print there if no other bar
follows it before the next session. It belongs to the day that ends. If one follows,
it is late trading and stays out. So does every such bar once the data have shown
trading outside the hours: an early bar, or a second one behind a close. A live run
can't know yet what follows, and takes the bar. If the day before had a print, the
day waits for its own, and ends with the next bar if none comes. Requests and
`time("D")` go by this, and over history so does `session.islastbar`. If the feed has
announced its prints (@ref streaming), trading outside the hours doesn't matter.

One such row in the file is enough, such as a single bar of 17:00. From there on each
requested day ends with the last bar before its close, and a bar at the close is in
none. Take that row out of the data, or announce the prints, and the later days have
them again.

A day that closes early goes by the same rule, with two differences. A feed without late
trading can go on behind an early close. So the bar at that close is the print only if
the day before ended with one or the feed has announced them. And where only the list of
all trading days names the close, `session.islastbar` stays on the bar before it.

On a day that closes early, bars can come behind that close while the usual hours
still run. The length of a requested bar says which of them it holds (*Holidays and
dates with hours of their own* in @ref timeframes). On such a day the last bar before
the early close shows the hour with its later rows over history, as on TradingView, and
a live run shows what has come by then.

On an `extended` chart within the day that has its `regular_hours`, a requested
day, week or month, or several of them, holds these hours alone, as on
TradingView. With `0930-1600` it opens at 09:30 and has the prices and the volume
of the bars up to 16:00, and it still ends with the last late bar. The exchange's
daily bars leave out a date that trades only beside these hours. If a run has them,
a day, week or month ahead of it is over only with that date's last bar. A chart bar
counts as soon as it trades in these hours. What trades in them on a listed day
off belongs to the next trading day, which opens there. A Saturday that the hours
leave out has them at the usual times if the run's lists name it as a trading day or
the exchange's daily bars hold it, and none if only its rows show that it trades. With
lookahead on, the new day shows from the first chart bar that opens at 09:30 or later.
In a live run on trades a week or a bar of several days can show one chart bar earlier,
on the one in which these hours open: where its first date is off and nobody told the
run. List that date in `session_holidays`, and it shows as over history. A `"1440"`
request counts minutes and holds every bar. The electronic hours of a future are
its `regular` ones on TradingView, so give the chart of a future that kind.

The session words go by the `regular_hours` of an `extended` chart or symbol, too.
`session.ismarket`, `session.isfirstbar_regular` and `session.islastbar_regular`
speak of these hours, `session.ispremarket` and `session.ispostmarket` of the
trading before and behind them. A bar is told by its opening: an hourly bar of
09:00 is still an early one, and the first regular one is that of 10:00.
`session.isfirstbar` and `session.islastbar` take in every bar of the chart.
Without `regular_hours` every bar of such a chart is in the market. On a Saturday that
trades, the words hold at the usual times, or as `session_corrections` lists it. But if
the hours name their days and leave it out, or if they name none and join a night to the
day with `U`, as in `1500-0500U0845-1345`, `session.ismarket`, `session.ispremarket` and
`session.ispostmarket` are false on it. Beside `regular_hours` with a break the last two
are false on it in any case.

A chart bar that the hours do not cover lasts as long as its timeframe says,
but not beyond the next opening: with `0930-1600` an hourly bar of 09:00 ends
at 09:30, and `time_close` says so. Every request on it reads what has closed by then.
On TradingView's chart with extended hours that bar ends at 10:00, and it does so in
a run that is given these hours, `0400-2000`.
`PINEFORGE_HAS_SESSION_KIND_V1` covers `session_kind` in both setters. In a
requests manifest, `symbols[key].facts` has `type`, `timezone`, `session`,
`currency` and `mintick`; `session` is the kind there. Add optional
`tradingHours` for the hours, `regularHours` and `extendedHours`.

Hours can name their days: `0930-1600:23456` is Monday to Friday. If the run's
bars hold a Saturday inside such hours, the market traded on it, and the date is a
day like the others. It has its own `D`, `2D` and longer counts take it in, and its
week and month hold its bars. On a chart of days `time_close("W")` names its close on every bar
of a week that ends with it, and so does `time_close("M")` for a month, as recorded on
TradingView. A live run that isn't told of the date names Friday's until its own bar comes.
The same goes for hours that name no days. A list of all
trading days (`symbol_calendar_days`) that leaves the date out between two of its days says
that it isn't one. Beside hours that name their days a chart within the day has no day for
its bars then: `time("D")` is na on them, and no requested day holds them.

With a night apart from the day, as in `1500-0500,0845-1345`, such a Saturday goes on into
Monday's `D`, as recorded on TradingView: one bar runs from Friday's evening to Monday's
close, it has Monday's date, and the new week and the new month open with it. So it is on
every chart, over history and live, whether or not the hours name their days. If Monday is
off, by the rows or by the run's days off, the Saturday's bars are a `D` of their own, and the
evening behind them is Tuesday's. The Saturday's week and its month stay its own then. To give
it such a day beside a Monday that trades, put it on the list of all trading days
(`symbol_calendar_days`), or list its hours as below. If you say nothing, it is Monday's. The
exchange's own daily bars (`strategy_set_native_security_feed`) say it for the requests beside
them: without a bar for that date Monday's bar holds it, and with one the date is a day of its
own. On hours that name no days a chart that the run joins follows such a bar, too. Where the
data end with the Saturday and the file's last bar is stamped on Friday's evening, nothing
says yet whose bar it is: it is Monday's on a chart of days, weeks or months, and the
Saturday's own on a shorter one, also inside another request. If the file goes on behind the
data, its next bar tells it. A chart of days, weeks or months that the run joins from shorter
bars ends with such a Saturday wherever this has a day of its own, so it has the bars of a
request. A chart of the
exchange's own daily bars can hold one for such a Saturday, stamped on Friday's evening as
Monday's usually is. There the time of the next bar tells: it opens before Monday's close.
If Monday is off, a stamp at midnight tells it by its date. Then the Saturday counts as if
the run had listed it with the usual hours. Each of these bars
closes on its own date, `time("D")` opens Monday's with the evening behind the Saturday, `2D`,
the week and the month take the Saturday in as a date of its own, and another symbol shows no
price from behind its close. What the run itself lists for that date comes first. The last bar
of a file and the newest one of a live run have no next bar, so the hours decide as for
Monday's, and a live run has to be told of a Saturday that is still to come. Bars before
the open or after the close stay out of all of these, as on a Tuesday. Hours that run
over midnight follow the same rule: with `1700-1600:23456` the bars from Friday 17:00 to
Saturday 16:00 are Saturday's day, and those between Friday's close at 16:00 and 17:00 are in
none. A week or a month that shows the exchange's own bars
(`strategy_set_native_security_feed`) ends with the last chart bar that these cover, so no
script sees a price before its chart has it. With a night apart from the day, the exchange
counts such a Saturday for the next week, and the week before is over on Friday.
The run says once which date it met
(`bars_on_unnamed_day`). List the date
with its hours in `session_corrections`, and it is a trading day for good, also for
`time_tradingday`, which goes by the named days until then. `session.ismarket` always goes
by them and stays false on that date.

`timeframe.change(tf)` is true exactly where `time(tf)` shows a new opening, on
the chart and in a request. With hours that cover the early and late bars, the
day, the week and the month begin with the first early bar and the hours count
from there. With the regular hours they begin at the regular opening. A bar
outside the hours belongs to no day: `time("D")` is na there, and the first bar
inside them again begins the day that opened in between. The same holds for a bar
beside the hours of a listed trading day. Leave out a lone bar ahead of Sunday's
opening where a comma parts the night from the day, as in `1900-0745,0830-1320`: a
chart of days joined from shorter bars begins Monday's bar with it, and `time("W")`
names the week before there. A bar that opens in a break of the hours
and trades behind it belongs to the day in which it trades, for a request of a day,
too: with `0900-1130,1230-1500` a bar of 60 minutes can open at 12:00. Behind an
early close there are two
exceptions: a period of several days goes on over such bars, and the next day
begins without a change of `"D"`.

In `time` and `time_close`, the words `"regular"` and `"extended"` stand for
hours of the symbol. Give both sets of hours, whichever kind the chart has:

```c
strategy_set_syminfo_string(s, "regular_hours", "0930-1600");    /* PINEFORGE_HAS_SESSION_HOURS_V1 */
strategy_set_syminfo_string(s, "extended_hours", "0400-2000");
```

`extended_hours` also says where early trading begins and late trading ends, for
`session.ispremarket`, `session.ispostmarket` and the first and last bar of the
day (@ref live_surface). A symbol without them keeps 04:00 and 20:00 local time.

The hours hold from Monday to Friday unless the text names its days. A date
given to `strategy_add_syminfo_session_holiday` has no session, unless a
session correction makes it a trading date.

A date can have hours of its own, from
`strategy_add_syminfo_session_correction` or from the list of all trading days
(`symbol_calendar_days`). The word that has the chart's own hours then has
those of that date. The other word ends as much earlier or later as the chart
does: if a regular chart closes at 13:00 instead of 16:00, `"extended"` ends at
17:00 instead of 20:00.

A Saturday or Sunday that the hours leave out can trade. On an `extended` chart
`time("60", "regular")` is `na` on such a date, as `time("D", "regular")` is, unless
`session_corrections` gives the date its hours: the list of all trading days alone isn't
enough. If the hours name their days, it is `na` there in any case, on a `regular` chart
too.

A text can also name the date itself, as a dated part. The engine takes such a
text as it is, so write the date into both. This one closes at 13:00 on
28 November 2025 and at 16:00 again from the next day on:

```text
0930-1600#20251128/0930-1300#20251129/0930-1600
```

`time("60", "regular")` and `time("D", "regular")` count from the opening of
the regular hours and read na outside them. A week or a month reads the
opening of its first session that takes place, on every bar, inside the hours
or not. It begins when its first weekday opens, even if that day is a
holiday, and then reads na until its first session opens. The same hours
written in the call, as in `time("W", "0930-1600")`, know no holidays and no
early closes.

A call with several days and hours of its own, such as
`time("2D", "1000-1500:23456")`, counts the days that its text names, here
Monday to Friday with holidays, from 1 January of each year. With such hours a
call for several days, a week or a month can skip a period: if no bar opens in
it before the hours of its last day end, the call is na until the next period
opens. It shows that one on every bar. On the daily chart of a share that opens
at 09:30, `time("W", "1000-1500:2")` therefore shows every second week.

`"extended"` follows the same rules on a regular chart. On a chart whose own
hours are the extended hours it reads like a call without a session. Trading on
a holiday belongs to the next trading date there, and opens its session (see
@ref timeframes).

On an intraday chart, `time_close("W", …)` of either word gives the opening of
the next week's first session, not the end of this week's last one. A month
closes the same way.

A time zone in the call moves both words alike. Without its hours,
`"regular"` reads the symbol's trading hours and `"extended"` reads like a
call without a session.

For a requested symbol, set the same two keys with
`strategy_set_symbol_facts`. The same call takes its holidays
(`session_holidays`), the hours of single dates (`session_corrections`) and
the list of all its trading days (`session_calendar`). That list replaces the
symbol's trading days whole: one
`open_ms,close_ms` pair per line, in order and without overlap. With it, a
trading day that begins on a holiday and ends on the next date is one day for
its daily bars and for averages that begin anew each day. An empty text takes
the list away. A request reads the hours of its own symbol, never those of the
chart. The bundled runners take the two keys for the hours as well: in the
chart's `--syminfo` file, in a symbol's `syminfo` of the `--symbol-feeds`
index, and in the `runtime_overrides` of `scripts/run_strategy.py`.

On each chart bar the site sees the **last bar of the other symbol that has
closed by the chart bar's close** (`lookahead_off`) or **that opened by the
chart bar's open** (`lookahead_on`). The chart bar's own times count, whether the
chart's bars came in as they are or are cut from finer ones. No calendar is guessed
for the other symbol, so a daily bar that closes after the chart's session close is
seen one chart day late, as TradingView sees it. The site's expression runs on **every**
bar of the other symbol, in order, so its history offsets and indicators run
over that symbol's own bars; inside it `bar_index`, `time_close` and
`syminfo.*` are the other symbol's. `gaps_on` reads na on a chart bar that
received no new bar; the generated `clear_security()` that blanks the site
there also clears the expression's own history series, as it does for a
same-symbol site, so under `gaps_on` an offset or an indicator inside the
expression starts over after each such bar (a codegen limit, not the merge's).
A symbol with no installed feed fails the run closed, naming the symbol and
the timeframe; a feed installed with no bars reads na on every chart bar, and
an invalid symbol reads na under `ignore_invalid_symbol`.
A script can also work the symbol out on each bar. Hand in the bars of every
symbol that it can name: each one is read by the same rules and keeps a history
of its own. The chart's own symbol reads the chart's bars. A symbol without a feed
then stops the run on the first bar that reads it.
For another symbol, `request.security_lower_tf` stops the run on an invalid
symbol by default and returns an empty array on every chart bar with
`ignore_invalid_symbol = true`. Historical runs
only: a stream refuses an installed symbol feed, and every setter answers -1
while a run is in progress. A native host has a merge of its own, one per input bar
(`NativeRunSpec::instrument_feeds`, @ref native_engine).

`scripts/run_strategy.py` installs a probe's pinned feeds, facts and recorded
request values (`strategy_set_recorded_series`, TradingView's per-chart-bar
fundamentals; a tape with a header only is a request na on every chart bar)
from `PINEFORGE_REQUESTS_ROOT/<probe>/requests.json` when that variable is set.

## The script_tf / input_tf model

Every backtest run takes two timeframe strings on
`run_backtest_full(...)`:

```c
run_backtest_full(s, bars, n,
                  /* input_tf  */ "",   // empty → auto-detect from bar timestamps
                  /* script_tf */ "",   // empty → defaults to input_tf
                  /* magnifier */ 0, 4, PF_MAGNIFIER_ENDPOINTS,
                  &report);
```

The runtime resolves them in order:

1. `input_tf` — what the bar feed actually is. If empty, it is the most
   frequent distance between consecutive `pf_bar_t::timestamp` values.
   Where that is no timeframe, the run asks for `input_tf` (@ref timeframes).
2. `script_tf` — what the strategy script believes it's running on.
   If empty, defaults to the resolved `input_tf`.
3. If `script_tf > input_tf`, the runtime aggregates input bars up to
   script-TF parents before each `on_bar` dispatch. The two timeframes
   are concatenated by an aggregator (ratio or calendar —
   `TimeframeAggregator`, `src/timeframe.cpp`).

The report exposes the resolved values and the ratio:

| Report field | Meaning |
| --- | --- |
| `input_tf_seconds` | Resolved input TF (after auto-detect). |
| `script_tf_seconds` | Resolved script TF (after defaulting). |
| `script_tf_ratio` | `script_tf_seconds / input_tf_seconds`. |
| `needs_aggregation` | `1` if input was aggregated up to script TF, `0` otherwise. |

## Switching timeframes — C

```c
pf_report_t r = {0};

// 1. Both empty → auto-detect input, default script to input.
run_backtest_full(s, bars, n, "", "", 0, 4, PF_MAGNIFIER_ENDPOINTS, &r);
//    r.input_tf_seconds  == 900   (15m, auto-detected)
//    r.script_tf_seconds == 900   (defaulted)
//    r.script_tf_ratio   == 1
//    r.needs_aggregation == 0
report_free(&r);

// 2. Explicit input + explicit higher script → 4:1 aggregation.
run_backtest_full(s, bars, n, "15", "60", 0, 4, PF_MAGNIFIER_ENDPOINTS, &r);
//    r.input_tf_seconds  == 900
//    r.script_tf_seconds == 3600
//    r.script_tf_ratio   == 4
//    r.needs_aggregation == 1
report_free(&r);

// 3. Explicit input, script defaults to input.
run_backtest_full(s, bars, n, "15", "", 0, 4, PF_MAGNIFIER_ENDPOINTS, &r);
//    r.input_tf_seconds  == 900
//    r.script_tf_seconds == 900   (defaulted, NOT inferred separately)
report_free(&r);
```

## Switching timeframes — Python (ctypes)

```python
# Same three calls, byte-string TFs; free each report before the next run.
for in_tf, script_tf in ((b"", b""), (b"15", b"60"), (b"15", b"")):
    lib.run_backtest_full(s, bars, n, in_tf, script_tf, 0, 4, 3, byref(r))
    lib.report_free(byref(r))
```

The full runnable harness — three tables walking the script_tf sweep,
the input_tf/script_tf pair matrix, and the bars of a lower timeframe
— is in `tutorial/run_mtf.py`. See the **Worked example** section
below.

## request.security_lower_tf — the codegen contract

The array holds one expression value per bar in the chart interval, in feed order.
For a named feed, earlier bars advance expression history without adding elements. Here is the chart-symbol pattern:

```cpp
class GeneratedStrategy : public pineforge::source::PineStrategyHost {
public:
    // Accumulator vector for the sub-bar values.
    std::vector<double> _req_sec_lower_tf_0{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // sec_id 0, target "1" minute, input_tf passed through from the
        // run-time resolved value.
        register_security_lower_tf_eval(0, std::string("1"), input_tf_);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        // Sub-bar 0 marks the start of a new chart bar — clear before pushing.
        if (security_lower_tf_sub_bar_index(0) == 0) {
            _req_sec_lower_tf_0.clear();
        }
        _req_sec_lower_tf_0.push_back(bar.close);
    }

    void on_source_bar(const Bar& bar) override {
        // _req_sec_lower_tf_0 is the Pine array returned by
        // request.security_lower_tf(sym, "1", close).
        // ... compute on it ...
    }
};
```

`register_security_eval`, `register_security_lower_tf_eval`, `lower_timeframe_fits`,
`security_lower_tf_sub_bar_index` and `security_series_slot_is_new` are the
Pine source host's (`source::PineStrategyHost`,
`src/source/pine_security_eval.cpp`). The kernel underneath registers a plain
aggregating evaluator and keeps the feed store; every `request.security`
rule on this page — lookahead and gaps publication, Heikin-Ashi, the
lower-timeframe arrays, the diagnostics below — is source-host state kept
per `sec_id` beside it.

### Validation rules

The requested timeframe must be **no larger** than the chart's, for both
chart-symbol and named-symbol arrays and whichever way the bars came in. An
array of the chart's own timeframe has one element, the chart bar itself.
Inside another request that one's timeframe takes the place of the chart's.

- As on TradingView, the unit decides first: second, minute, day, week,
  month. With the same unit the count decides. So `"1D"` is larger than
  `"1440"`, and `"14D"` is smaller than `"1W"`: inside a weekly request the
  array holds one such element or none. On a weekly chart itself the run
  stops, because the rows of a chart bar are counted there.
- With `ignore_invalid_timeframe = true` an array of a larger timeframe is na
  and the run goes on: the compiled script asks `lower_timeframe_fits` and
  makes no such request. A text that is no timeframe still stops the run.
- For the chart symbol, the target must be a whole multiple of the evaluator
  input. A month counts as one where the input divides a day. A target finer
  than the input has no loaded bars, so its array is empty.
- A named request reads its installed timeframe directly. The chart
  input's grouping rules do not apply to that feed.
- `lookahead` and `gaps` must be off (TV does not expose them on this
  builtin and PF refuses to fake them).

Violations raise at run-time with a precise diagnostic, e.g.:

```
request.security_lower_tf: requested timeframe '30' must be finer than script
timeframe '15'. The timeframe must not be longer than the chart's.
```

### Length of the array

An array has one element per requested bar that ends in the chart bar, however many
input bars that requested bar has. As recorded on TradingView, a bar of three minutes
with a single traded minute is an element, dated by its own opening, and one without
any trade is none. The market's hours can cut the last bar of a day short: a stock's
day from 9:30 to 16:00 has seven elements of an hour, the last one from 15:30 on. Only
a requested bar whose time is not over yet waits: the one in progress where the data
end, or in a live run. So the length can vary from one chart bar to the next,
including zero.

Input bars can come before the opening of a day or behind its close. Their elements are
in the array of the chart bar like all others: an hour from 15:30 on then goes on to
16:30, and an array of 5 minutes has twelve elements there. Only a closing print, a
single bar at the close itself, makes none of its own. Where the hours go on for its
minute, as in `0845-1345E0845-1346`, the last element has it. A chart of days, weeks or
months that the run joins from the input bars leaves the bars outside the hours out, and
their elements too.

A day that closes early is different. As recorded on TradingView for shares that closed
at 13:00, a chart bar that opens before the close holds only elements that open before
it, too. The hour from 12:30 on has the bars up to 13:30, while an element of 30 or 45
minutes has none from behind the close. The run has to know such a day (*Holidays and
dates with hours of their own* in @ref timeframes).

For example, with one chart request, 1-minute input, a 15-minute chart and a
1-minute target, a chart bar without a hole gives 15 elements, and the report
counts every input bar once in `security_feeds_total`.

## Worked example

`tutorial/mtf/` ships two strategies side-by-side:

| File | Demonstrates |
| --- | --- |
| `tutorial/mtf/strategy_htf.pine` + `generated_htf.cpp` | `request.security` (HTF SMA filter on a 15m chart). HTF is an input — sweepable without rebuild. |
| `tutorial/mtf/strategy_ltf.pine` + `generated_ltf.cpp` | `request.security_lower_tf(syminfo.tickerid, "15", close)` on a chart cut from 15m bars — the range inside a chart bar as an entry signal. |
| `tutorial/run_mtf.py` | Three tables: script_tf sweep, input_tf/script_tf pair matrix, the bars of a lower timeframe. |

Build:

```bash
cmake --build build --target strategy_tutorial_mtf_htf strategy_tutorial_mtf_ltf -j
python3 tutorial/run_mtf.py
```

Expected (excerpt):

```
Table A — script_tf sweep, fixed input (HTF .so)
 script_tf  in_s  sc_s ratio agg?  in_bars  sc_bars  trades    net_pnl
        ""   900   900     1    0      672      672       2   +4381.53
      "15"   900   900     1    0      672      672       2   +4381.53
      "60"   900  3600     4    1      672      168       7    -888.46
     "240"   900 14400    16    1      672       42       1   +1387.95
```

Numbers depend on the OHLCV snapshot.

## See also

- @ref timeframes — TF strings, auto-detection, calendar vs ratio aggregation.
- @ref magnifier — the path inside a bar for fill resolution.
- @ref tutorial_macd — single-cadence baseline this tutorial extends.
