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
it closes, even if it opens earlier. Where nothing trades in that one, there is no
such chart bar, and the bar is in no array.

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

These feeds are cut by the chart's own bars. They are the run's input, or, where its
input is finer than the chart, the bars that the run joins from it. There
`strategy_set_chart_bars` can hand them in with prices of their own. Hand in every bar of
the chart up to and with the one that isn't over yet: what comes behind the last bar that
you hand in, the run joins by itself. The orders are filled on the finer input, while the
requests read the feeds. The first feed divides the chart's timeframe, or a day on a chart
of months. A live run refuses the feeds at its beginning: nothing could bring it their
later bars.

In a file of days, weeks or months, stamp each row at the time when its market opens: a week at
the opening of its first trading day. A file whose days, weeks or months are cut or stamped
elsewhere can be read a bar early or late. Name your days off (`session_holidays`), and a weekend
date that trades with its hours (`session_corrections`).

A chart bar of several days, weeks or months that you hand in begins with the day that its
time names, whatever stamp it has. Where the market opens that day on the evening before, the
bar opens then, and `time` says so. On hours with a night, stamp a chart bar of one day at its
opening. With midnight as its stamp the run joins that day itself and doesn't take the prices
you handed in.

Beside a daily file a week or a month that you hand in can have any stamp inside the first
day that the file has for it, such as midnight of its date, or the evening on which the
market opens it. If its stamp lies behind the opening that the hours give this day, the chart
takes the prices of the days and not those of your bar, unless the file stamps the day alike.
The run is refused where it can't say which of the feed's rows a chart bar has. That is so
where the file stamps the first day of a chart bar inside the hours of the day before. With
the days stamped at their openings it runs.

A feed can go on behind the run's own data. No request shows what lies there, also with
lookahead on: a chart bar that the run joins ends for them with the run's last row, and the last
one of a chart within the day ends as every other one does, such as at a break.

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
(A chart that is run from daily bars has one for that Saturday, too, and each shows its own.)
Where they are weeks or months stamped at closes, the prices of the chart's bars tell whether
such a bar ends at its stamp or begins behind it. Where they don't, a request that the script
makes while it runs keeps the chart's own bar.

Such bars of the exchange can end before the chart does. From there on the chart's own
bars tell the days, weeks and months, and they alone make the week and the month in
which the exchange's daily bars end. The `time` of that week or month is its opening,
whatever stamp those daily bars carry, unless the run has a list of all trading days
(`symbol_calendar_days`). There is one exception: on a chart of daily bars whose hours have
a night apart from the day, such as `1500-0500,0845-1345`, that week and that month hold the
exchange's days alone, and they keep the last price on file until they end. Such bars can
also begin after the chart, and within the day single ones can be missing. In place of all
these a request of the chart's own
timeframe has the chart bars themselves, and a shorter one bars of the run's rows. Within
the day a bar counts as missing if others open at the same time on some other day: a file
of the regular hours lacks no early bar. A day, a week or a month without a bar between two
others isn't missing for a shorter request. The bar before it lasts up to the next one, as
that of a holiday which the exchange joins with the day behind it. Where no rows of the run
divide the requested timeframe, the request keeps its last value.

Within the day a bar on file shows once it is over, and never sooner: at the end of its full
length, where the next bar on file opens or at the close, whichever comes first. It can go on
behind the bar of the run in which it opens. A day opens late behind a holiday, say, it closes
late, or a Saturday trades, and nobody told the run, or the file is cut at whole hours where the
market opens at half past. Then it shows with the bar of the run in which it ends, so late by a
part of its length, and a bar of the run in which none on file ends shows its own rows. Give such
a date its hours (`session_corrections`), beside all days off and all days that close early or
beside a market profile that has them, and each bar shows from its very end on.

They can also go on behind the chart's end. With lookahead on, the week and the month in
which the chart ends then hold those later days, too, as recorded on TradingView.

Between two chart bars they can have a day, a week or a month in which the chart has no bar,
as while a share is halted. It is a bar of a longer request all the same. As recorded on
TradingView for days, the first chart bar behind the halt shows the last of them, and
`bar_index` has counted each. With lookahead on that chart bar shows its own day, and the
others lie before it. A week or a month that ends with such a day isn't over on the chart bar
in front of the halt. The first one behind it shows the whole week or month.

Beside a chart of shorter bars each bar of the exchange counts from the opening of its session,
whatever stamp it carries. At midnight that is the session of its date, inside the hours
the one that holds the stamp, and between two sessions the one that opens next: with the
hours `1800-1700` a daily bar stamped at 17:00 is that of the day which opens at 18:00.
On a chart that is run from daily bars it belongs to the same date, and it takes the stamp
that the run's bar of this date has. Behind days off a day can open on the evening ahead of them.
If nobody told the run of these, a stamp at that opening has the date of the first of them, while
one at midnight or at the close names the day itself. If only one of the two files names it so, the
two bars belong together where they open at one price, and a week and a month go by that date.
A week or a month takes the stamp of its first date. If most bars of a file have the stamps of
the run's daily bars, both are cut at one time of the day, whichever it is, and a week or a month
opens with the daily bar of its stamp. If the
run's days are stamped at their close, a week or a month can carry the stamp of its first day,
too, and opens with that day. The file shows it where the next day lies in the same week or
month at most of its stamps. With a break between two days only the stamps at a close count for
that: the midnight of a place in the west can lie at the close in winter and an hour ahead of it in
summer. No bar of such a file ends at its stamp. One of the
two files can stamp its days at their close and the other one at their opening, and round the
clock no stamp tells it. Then the opening prices say which bars belong together: if most bars of
the exchange open at the price of another bar of the run, each takes the stamp of that one. Hours
such as `1700-1700` leave no close between two days. There a daily bar stamped at 18:00 lasts
from 18:00 to 18:00, and its date is still that of the hours that hold its stamp. So Friday's
bar ends with Friday, and the trading of a Sunday from 17:00 on belongs to Monday's. A list of
all trading days (`symbol_calendar_days`) says which dates trade, and beside it a requested day
ends at 18:00 all the same, and so does a month with such a last day. It is the same with days
that a file cuts at any other time inside the hours, as at 11:00: they last from 11:00 to 11:00.
Several days, such as `2D`, are made of the chart's own bars and end at 17:00.

A daily row shows once it has ended. If your file cuts its days an hour behind the close of the
hours, as days cut at 22:00 UTC do in New York's summer, a chart of minutes sees the row an hour
behind the close and a chart of days on its next bar. On Fridays and ahead of a day off nobody
trades in that hour, and the row shows at the close. Without such a file the run makes the days
from the chart's own bars, up to the close.

A file can cut its days, weeks or months at the midnight of another place, inside the hours of
its own market. Where the prices of the run's own bars show it, each of its bars lasts from its
stamp to the next one, and no hours and no list end it sooner. The last one on file ends at the
next such midnight, or with the last hours before it. If the run's bars begin ahead of the file and
the file begins in the middle of a session, its first bar also holds what they trade there in the
same day, week or month. Ahead of a file that begins with an opening this is a bar of its own. A
request shows such a bar with
its last price, and with lookahead from its stamp on. So on a chart of days, whose bars end with
the hours, a day that is cut behind them shows on the next chart bar. A week or a month without
bars of its own is made of such days, each for the date of its first row. A day off that the run
knows is such a date as well if the file has one bar for it and another one for the next trading
date, and the run's bars show that it traded, or the night in front of it (@ref timeframes). So a
month whose last weekday is a named day off ends with the bar of that day then. If one bar holds
both dates, it counts for the next trading date, and so does a bar of the day off that has nothing
but the evening with which the next trading date opens.
But if a single week or month on file closes with that day,
several of them hold it with that one. The short day of a Sunday evening counts for Monday. A day
that is stamped at 13:00 beside rows of an hour from
8:45 to 13:45 counts for the next date: its first row is that of the evening, or of the next
morning. Some files leave the short day of a Sunday out. Then the evening belongs to
Monday's bar, and Friday's ends on Friday, if its volume, or its high, low and close, are those of
the rows up to there. So does a week or a month that ends with that Friday. An array in such a week
or month goes by the hours: it holds the
rows of these dates, and what the last day on file has of the next date comes in the next array.
The weeks from which a chart is run can be cut alike and end with the short day of a Sunday. Then
they open at the price of Monday's, and a request such as `"2W"` is made of the chart's own weeks.
The same holds for months. The prices show
the cut beside bars shorter than a day: a bar on file opens with the run's bar at its stamp, and
has the volume, or the high, the low and the close, of all of them up to the next stamp. Weeks
and months that open and close with the days on file are cut as these days are, also where each
stamp of theirs lies between two sessions, as 14:00 beside `1500-0500,0845-1345`: a week goes on up
to the next Monday at 14:00 then. It is the same where the run's own bars are days. A week or a
month that opens with the day at its stamp and closes with the one in front of the next stamp lasts
from stamp to stamp, also on a chart of weeks or months that the run joins from these days. Several
weeks, such as `2W`, and several months, such as `3M`, go by the dates of these days there. On a
chart within the day they are made of the weeks and the months on file, as `W` and `M` show them.
Where the prices don't show it, a bar counts for the date of its
stamp, and it ends with the hours if these
have a close between two days or are `24x7`. So cut such a file where the hours open. The chart's
own days, as `time("D")` tells them, go by the hours where these have a close between two days,
and several days, such as `2D`, are made of the chart's own bars.
The last week or month of a file that is cut also ends with its own last session, such as Friday's,
if the data end there and it is made of them: it doesn't wait for a cut in Monday's session.

In any other file a single bar can go on over the end of a day on your list. Where your list
names an evening as a day of its own and the file has one bar for it and the day behind it, that
bar lasts up to its last price, too. So does the bar of a day that opens with a day off which your
list leaves out, as with the short session of a holiday that the exchange counts for the next day.
The run's bars show it: the bar on file opens with the first of them and has their volume, high and
low. It can close at a price of its own, as from an auction. In a file with other volumes, its high,
low or close has to be one that only the later day has. In doubt a bar that begins with such an
evening or day off waits for the day behind it: it ends with the evening only if its volume or its
prices show that it has no more, or if an evening before has a bar of its own on file. If your data
end inside such a bar, it isn't over yet. A week or a month whose stamp names its first date opens
with the first of its days on file, also if that one opens with such a day off.

The exchange's own daily file has no bar for a day off. If your bars, shorter than a day, trade on
one, as on many holidays of futures markets or in the night in front of one, the bar of the next
trading day holds that trading, and many exchanges stamp it where the day off opens. A file that has
lost the row of a trading day looks the same: the bar in front of the gap is stamped where its own
date opens. So a run over history that was told of no day off takes none out of the file. It counts
each date on which your bars trade as a trading day, and a requested day, week or month can end too
early there. The run names every such date for which the file has no bar, once
(`days_missing_in_daily_file`, @ref report_schema), and with it the date in front if the bar of that
one can hold both. Look them up in the exchange's calendar. If one of them was a day off, name all
days off of your bars' years in `session_holidays`. If none was, complete the file. An empty list
(`"session_holidays": []`) says that the market has no day off, and then the run names none.

It names none either beside a file that a clock has cut (@ref days_cut_elsewhere), beside one that
dates each day by the evening on which it opens, so that no bar has the date of a Friday, and beside
one that is stamped at the closes while no price shows it. Nor does it for the types `forex`, `cfd`
and `crypto`, in hours without a close between two days, and on a chart with early and late trading
(`session_kind` `extended`).

An entry for a date (`session_corrections`), or your list, can also join a day off that trades with
the trading date behind it, as futures do. If the file has a bar for each of the two, a requested day
on a chart within the day is each of these bars: the first one is over with its own last price, and
the second one opens with the session behind the day off, also where it is stamped at the close in
front of that.

With a night apart from the day, such as `1500-0500,0845-1345`, the night in front of days off that
nobody told counts for the next date that trades, and a week or a month opens with it. The exchange
can have that night as a day of its own, as in front of days off that fill a week. Then it ends the
week and the month before. A file of whole days shows it. Without one, or beside days that another
place's midnight cuts, the prices of the weeks and months do: the next one opens with the first
price behind the days off, or the one before closes with the last price of the night.

A file can also stamp each bar where it ends, Friday's day or its week on Friday at 17:00. Where
the prices of the run's own bars show it, the bar is that of the day, the week or the month that
ends there. Its close shows it if a bar of the run has that price, too. An exchange can have closes
of its own, as from an auction. Then the opening prices show it. They also show it where a week or a
month is stamped at the close of its first day, and the bar opens with that day. Beside a chart of
days, weeks or months the highs and the lows can show it of the others: what trades between two
stamps of such a file lies inside the bar that ends with the second one.
With either stamp the week or the month opens by the usual hours, unless the
run's bars show another first day, such as the night in front of a day off that nobody told, or a
Saturday that trades. Where neither its stamps nor its prices tell it, a file that stamps each bar
at its own close is read one session late: stamp its bars at their opening. The run warns of it then
(`exchange_bars_stamped_at_a_close`), of days only where its own bars are shorter than a day. In weeks and
months without the dividends the prices of the older bars are lower than those of the run's own bars, and
the highs and the lows can say the wrong thing: that each bar ends at its stamp, though it opens behind
it. A request shows its last price from its first day on then. The places of the opening and the close
between the low and the high stay as they are. If they say otherwise, or if they say nothing and the
highs and the lows don't agree among themselves, the run warns with the same code. On
hours without a close between two days, such as `1700-1700`
and `24x7`, the run leaves the days of such a file out. It shows days of its own bars then, at the
right time, but not with the prices on file. On `24x7` no warning comes.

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
exchange has no bar for them, so its week shows from the first date that it has, also where the
run lists hours of its own for such a date. In a run that
is given its `regular_hours`, these say it instead. A stamp
where a later part of the hours opens, like 08:45 beside `1500-0500,0845-1345`, moves
nothing: that day opens with its evening.

A stamp can also only date a whole trading day, as the midnight of another place does: 23:00
beside `1700-1600`. The opening prices show it. If most bars of the file open at the price of the
first row of their session, and not at that of the row at the stamp, each of them begins with its
session. That opening is its `time` then, and with lookahead on it shows from there. So it is at the
midnight of any place and on all hours, also where these leave no close between two days or trade
round the clock. The prices tell the date as well: the one that the exchange's clock has at the
stamp or the next one. Weeks and months that are stamped alike go with the days on file. One that is
dated by the evening before its first day keeps that stamp as its `time`. A file of another source
has prices of its own, and there the shape of its bars shows which day each of them holds
(@ref days_cut_elsewhere). Where that tells nothing either, as on a market that hardly moves, each
bar shows from its stamp on: stamp such days at their opening or at the exchange's midnight.
Date a week or a month by its first day. Many exports date a week by its Friday, and a date at midnight
is read as the day on which the bar begins: on a chart of days a request shows an older bar then,
about a week or a month late, never one from the future. But a month that bears the date of the evening
on which it opens can show a day too early. No month begins with the last trading day of a calendar
month. So where the run takes two months or more from such a day on, it warns (`days_cut_elsewhere`).
Many files date a week by the Sunday behind it, as pandas' `resample("W")` does, and a month by its last
day. Where the prices of the chart's bars show that the bars of a file hold other weeks or months than
those that begin at their dates, or where most dates are no first days, the run says so
(`bars_carry_dates_alone`, @ref report_schema) and still reads each date as the first day.

A chart of several days, of weeks or of months goes by such stamps in every run: a finer
request with lookahead shows the last bar that isn't stamped behind the chart bar's own
opening. So a week stamped at 09:30 shows Monday's day, and one that opens at 04:00 shows the
last day before it. Weeks or months that come in with a stamp in the pause ahead of their session,
such as 17:00 on a Sunday beside `1800-1700`, show the day before them, too, and the run warns of it
(`chart_bars_stamped_ahead`). If they carry dates and no times, each has to bear that of its first day.
One that bears its last date, such as a Sunday, stands for the week or the month behind it, and a
request shows prices of that one. Two such bars bring the same warning.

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
warning `request_timeframe_not_multiple`. A request within the day adds it beside a feed
installed for its own timeframe, too. Where an auxiliary feed covers only part of
the chart, a chart bar outside it counts whole.

A month ends inside a week in the same way, and so does `"14D"`. On a chart of several days,
weeks or months such a request ends with its own last day too, where the run has bars finer
than the chart's. On the chart's own bars alone it can't: there a month takes each week that
opens in it, up to that week's close, and the run adds the same warning. For the usual
`request.security(syminfo.tickerid, "1M", close[1], lookahead = barmerge.lookahead_on)` on a
chart of weeks, hand in daily bars as an auxiliary feed, or let the run join the weeks from
daily or shorter bars. The exchange's own daily bars on file
(`strategy_set_native_security_feed`) give a month its prices as well, but not several days:
these are still counted from whole weeks, with the warning. Its monthly bars on file do so for
several months: `"3M"` ends with the last day of its third month, if the file has all three.
Where one is missing, the chart's bars make it, with the warning. On a chart of several days,
hand in the daily bars, too, as a second feed or as the input, and list every day off of that
year in `session_holidays`, New Year's Day among them. The run warns where nobody has named one
(`days_off_not_named`, @ref report_schema).

A file of the exchange's own `"2D"` or `"3D"` bars beside a chart of weeks or months is read as it
stands. Each bar has so many trading days from its own stamp on, up to the next one on file, and
each year begins a count of its own. So a day off that nobody told the run moves none of them, and
the bar of a Friday and the Monday behind it comes with the Monday's week. A week can carry the
stamp of a Monday off, and then its price has to tell that nothing traded: a bar of the file that
closes with the chart bar is over with it. Where the prices of the two files differ, such a bar
comes one chart bar later, and no bar shows a price from behind it.
The last bar on file has as many days as the others, by the run's own bars and behind these by the
hours. So on any chart, also one of days or hours, it comes with the last of them, and one that the
data cut short doesn't show.

As recorded on TradingView, a `"7D"` request on a chart of weeks is read as a longer
timeframe: with lookahead on, a week sees the seven trading dates that hold its start. It sees
them to their end, and so it does `"5D"` in a week with a day off, where these go on behind the
week. The run needs the days for that. On weekly bars alone `"7D"` reads each week's bar, from
the second one on, with the warning.

A day counts as the date on which it trades, whether your file stamps it at its opening or at
its close. Its bar holds what trades from the one to the other and nothing of the next day, in
every request: in shorter and longer bars, in an array, for another symbol and inside another
request. `time`, `time_close` and `timeframe.change` of several days count it for that date, too.
On a market that never closes nothing in the stamps tells the two apart: stamp the days at their
openings there. Otherwise a chart of `2D` or `3D` can show a price too early, also with the
exchange's own days beside it, and so can a longer request (see the three kinds of files further
down).
A chart bar of several days, weeks or months that your file stamps at its close begins behind the
close of the bar before it: the requests that read a feed beside the chart find all of its days in
it, and none in the bar before. It ends at its stamp, also where the calendar counts such bars
otherwise. Nothing tells where the first bar of the file began: a week or a month that began before
the file's second bar can have no value there. Stamp the bars at their openings to have it.
A row stamped at midnight, by the exchange's clock or at 00:00 UTC, carries only a date and
counts as that one, also west of UTC, where this moment still belongs to the day before. Where a
market opens on Sunday evening, a file with days from midnight to midnight has a short day for
that Sunday: the first hours of Monday's session. In a week or a month it counts with that session,
whichever place's midnight cuts the days. That holds for the requests on a chart of weeks or of two
days that the run joins from such days, too. But weeks or months on file that are cut at the same
midnight end with that evening. Such a week is over with its last price on the Sunday, not on the
Friday, and `2W` is made of two of them. In the same way `2M` is made of two months. It ends with
the last of them, at any hour at which the file cuts it. Where days are on file, too, such a bar has
their prices. A day that goes on behind its end counts for the next one.

The midnight of another place can lie on the date before, too, and ahead of its close: London's is
19:00 in New York, beside `0400-2000`, and Singapore's 10:00 in Chicago, beside `1700-1600`. A file of
days that is stamped so has its Mondays on Sundays, and by that the run knows it. Each day counts
for the date behind its stamp then, as if it were stamped at its opening. In a file of a few days
without a Monday nothing tells it: stamp them at their openings or at midnight. A market that trades
from Sunday to Thursday has bars on Sundays as well. Name its days in the hours (`0400-2000:12345`)
or hand in the list of all its trading days, and each of them keeps its date. By either the run knows
its weeks on file, too: each lasts from its Sunday up to the next one, and is over with Thursday's
last bar. A live run goes by its
history. In winter London's midnight is 00:00 UTC, and such stamps carry the date itself. So a run
that began then stops at the first bar behind the change of London's clocks.

The midnight of a place in the west can lie behind the close of the same date: that of Los Angeles is
17:00 by the clock of Tokyo, beside `0900-1500`, and 16:00 in summer. A file of days that is stamped
so has bars on Fridays and none on Sundays, and by that the run knows it. Each day counts for the
date of its stamp then, as if it were stamped at its close. It is the same with days stamped at
23:59 of their own date. The weeks and months of the file can have the stamps of their first days.
In a file of a few days without a Friday nothing tells it, and each day counts for the session that
opens next. Nor does it where such a stamp lies in the evening that opens the next day, as 16:00
does beside `1500-0500,0845-1345`: stamp these days at their openings. A stamp at 14:00 there can
name the session that opens an hour later as well, also on a Friday. The days off on the list of all
trading days tell it: a bar stamped on one of them is the next day's, and so are the others then.
So does the first bar, if it lies ahead of the first day on that list, for it can only be that day's.
If the last one lies behind the last day on it, each has ended at its stamp. Else shorter bars tell it
by their prices, or the exchange's own weeks and months, as below. Where nothing does, each day counts
for the date of its stamp, and the run warns of it (`days_stamped_at_a_close`): if your file names the
later session, a week begins a day late and ends with the next one's first day, and with lookahead
it shows that day's price from the future. Stamp the days at their openings then.

A daily, weekly or monthly bar stamped at a close of hours in one stretch that open again on
the same date counts for the session that opens next, unless the file has a bar at Friday's
close. With the hours `1800-1700` one stamped at 17:00 is that of the day which opens at 18:00:
for its `time_close`, in every request, and on a chart of several days, weeks or months that the
run joins from such days. A file with a bar stamped at Friday's close stamps each day where it
ends, also beside such hours and beside `1700-1700`, which open again at once. There Friday's
close tells nothing if the run is told of a Saturday that trades, since that one opens then. A
live run goes by the history with which it begins: a bar that comes later doesn't change how the
stamps are read. A share's bar stamped at 16:00 is that of the day which ends there. (One of the
exchange beside a chart of shorter bars is that of the next day, as said above: stamp such bars
at their opening.) So Friday's
doesn't make the Saturday behind it count in several days, and a Saturday that trades counts by
its own bar, in its own month. The bar of such a day ends at its stamp: where the data stop on a
Thursday, a requested week isn't over, as with the same days stamped at 09:30. A day that closes
early counts like every other one, whether or not the run is told of it. In a file that stamps
Monday's bar on the Sunday one at Friday's close is a Saturday's, also where `session_holidays`
names that Friday: the Saturday counts as if you had listed it with the usual hours.

On a chart that is run from daily bars, or that the run joins from them, their stamps never
change which dates stand together in a bar: it holds the same ones as with each day stamped at
its opening, and so does every request on it.

Three kinds of files look like another one, stamp for stamp. On a market round the clock a day ends
where the next one opens, and the run takes each stamp for an opening: a file that stamps each day
at its end is read one date late. Another symbol then shows prices from the day behind it, however
many days the file has. Stamp each day at its opening. The exchange's own daily bars beside such a file
(`strategy_set_native_security_feed`), stamped at their openings, tell the two apart by their
prices, and so do its weeks and months. A file of several days, weeks or months stamped at their ends
is read one late in the same way. There the exchange's daily bars tell it, whatever stamps they have
themselves: a week closes with its last day. Beside a chart of such bars they tell it of the exchange's
own weeks and months as well. A stamp at a close, such as 16:00 beside `0930-1600` or Friday's
17:00 beside `1700-1700`, it takes for the end of that day. A file that stamps each day at the close
of the one before, Monday's at Friday's, has the same stamps and is read one date early: the requests
of a chart of such days show an older price, but none from the future, as the other reading would
where the days do end there. With lookahead on, a requested week or month holds the next one's first
day, too. It is the same beside hours with a night apart, such as `1500-0500,0845-1345`. Stamp the
days at their opening instead, or hand in shorter bars: an auxiliary feed beside a chart of days,
weeks or months tells the two apart by its
prices. A bar that ends at its stamp closes with the shorter bar that ends there, and any other one
with a later one. At least five of the first bars have to say the same, or one in a file of five or
fewer, and none of them otherwise. Where the closing prices don't tell it, as with closes from an
auction, the opening prices do: a week or a month opens with its first day. The run needn't know a
day off or an early close for that.
The exchange's own weeks or months (`strategy_set_native_security_feed`) tell it of days, too: each of
them opens with its first day, at the price of that day. The exchange's own days tell it of the weeks
and months of a chart, as those of an auxiliary feed do.
A file of a few days can have neither a Friday's stamp nor a Sunday's, as one of three days at 17:00
beside `1800-1700`. Then nothing in it tells the two apart, and the run warns of it
(`days_stamped_at_a_close`). The chart reads each day as the one that opens next, but
each day ends at its stamp for the values of another symbol: they can be a day old, and none comes
from the future.
The days of an auxiliary feed beside a chart of weeks or months can be stamped at the close of the one
before, too. A week opens with its first day, so there the chart's opening prices tell the two
apart. If no chart bar opens at the price of a day, each day counts as the one that ends at its
stamp, and a week can show the first price of the next one. The run warns of it then
(`days_stamped_at_a_close`). A stamp
at midnight is taken for the date: a file whose days really run from midnight to midnight UTC, beside
a market whose day begins in the evening, gives a requested day before its last hours are over. A
file with each day stamped at its opening is always read right.

Inside a request every word of the time and of the session speaks of the
requested bar, not of the chart's bar: `time`, `time_close`, `hour`,
`time_tradingday`, `timeframe.period`, `timeframe.change()`, `session.ismarket`,
`session.isfirstbar` and the others. This holds for every symbol and every timeframe,
also for the chart's own, also with lookahead on, and also on a chart with bars
outside the regular hours. On bars of several days, of weeks or of months, on the chart
as in a request, `time_tradingday` names the last trading day of the bar, as recorded on
TradingView: on a weekly bar that is a Friday in most weeks. A bar that isn't over
yet has the last one that the hours and the run's lists give it.

A text of trading hours can carry letters. `U` joins two windows of one day. `S` between
them stops the count for the break, so a bar that the break cuts goes on behind it. `F`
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
yourself. A live run has the trades of the minute in that bar, and a row of its own for
it as well (below).

In some markets an auction gives the last price some minutes behind the close. With plain
hours, such as `0930-1200,1300-1600`, a bar of 16:08 is in no day. Each day then closes at the
price before the auction, and a chart of days, weeks or months that the run joins says how many
bars it left out (`bars_outside_named_hours`). Give the window an ending that holds such a bar:
`0930-1200,1300-1600E1300-1611` counts a bar up to 16:10 to an afternoon that closes at 16:00. Look
in your own file how late these bars come, and write the ending so that the latest of them lies
inside.

A date with other hours, such as a half day, can have its auction at another time. Give such a
date hours of its own in `session_corrections`, with an ending that holds it.

A script's live run joins such a bar in the same way, however long the ending is, once your feed
has sent one, in the history or live. The last bar in front of the close then waits until the
ending is over, by a bar or a time that says so (@ref streaming). If the history has none, the
first one that comes live is too late for its bar, and the run names it. A program of your own on
the native interface joins none: leave such a bar out there, or join it to the last bar in front of
the close and send the two as one.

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
opening. The rows can end the outer bar ahead of the close that the hours name, as in a
week whose Friday is off, though nobody has told the run. Without lookahead the inner
request then ends with the chart bar that shows the outer one: Thursday's last bar has no
price of Friday. A feed is looked up by the symbol and the timeframe of the inner request, so
the host installs that one as well. A request of the chart's symbol inside one of
another symbol reads the chart's own rows by the chart's hours. All of this holds for an
outer request that is known only during the run as well, and for more than two requests
one inside the other. A bar of another symbol is calculated as the chart bar opens, so it
needs a run over history.

## History from before the chart's first bar

The requests on the chart's own symbol start with the chart's first day. TradingView has
bars from before it, a run only those that you hand in, so a 200-day average on a chart of
minutes is `na` until 200 days have passed. From 2.0.0 on you can hand in the exchange's own
bars from further back, a feed for each timeframe that the script requests, and name their
first day:

```c
// The chart begins later, the days and weeks on 1 January 2020.
strategy_set_native_security_feed(s, "1D", days, n_days);
strategy_set_native_security_feed(s, "1W", weeks, n_weeks);
strategy_set_syminfo_metadata(s, "security_range_start_ms", 1577836800000.0);
run_backtest_full(s, bars, n, "15", "15", 0, 4, PF_MAGNIFIER_ENDPOINTS, &r);
```

Without `security_range_start_ms` the earlier bars are no history. Days from before the
chart make no weeks or months: these need a feed of their own. With this setting an
auxiliary feed of finer bars brings the history of every longer timeframe, too. The other
way, in older versions as well, is a longer chart: hand in its bars from further back, and
say with `strategy_set_trade_start_time` where trading begins. The earlier bars calculate
and place no orders. [The guide of the image](../../docker/README.md#matching-a-tradingview-backtest-range)
shows the same with files.

In Pine a request with `calc_bars_count` has bars from before the chart, too. On a chart of
twenty days `request.security(syminfo.tickerid, "D", close, calc_bars_count = 100)` has a
value from the chart's first bar on. Here it has one from there on as well when you hand in
the days and name the first one, as above. It takes its hundred days and no more, however many
you hand in. The day that you name holds for every request of the run, so one without a count
begins there, too.

Give a run no more history than TradingView had. A function such as `ta.highest` that a bar
can skip, behind `and` or in an `if`, remembers the bars that reached it, so more history can
change later trades, too.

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
`session_holidays` or `session_corrections` tells which day that is and when it closes, and
shows the last bar of the other symbol whose `time_close` isn't behind its own. Told
by none of them, the bar lasts to its usual end: beside a Friday off that nobody told, a chart
bar of a week shows what the other symbol closed on that Friday. No bar of the exchange's own
goes on over the opening of the next one, though. With a night in front of the day, as in
`1500-0500,0845-1345`, the evening before that Friday opens the next week, so the week in
front of it ends there, on Thursday at 15:00. A chart bar of several days that the run joins
from shorter ones ends by its bars, with the last date that has one, once a later bar shows
that the days behind it had none. What a run says about a day that nobody told stands below
(@ref untold_close).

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

A bar can open exactly where trading ends: at the close of a day, or in front of a break
inside the day, such as noon or the end of a night. It is the print there if no other bar
follows before the hours open again, and it belongs to the day that has traded up to
there, to its week and to its month. A later one that stands alone changes nothing: where
trading goes on behind a close there is no pause. Two bars in a row show that, the first of
them at the close or behind it and the next one no more than one bar of the file later. So
beside `0900-1330` a file of five minutes can have the closing auction at 13:30 and one more
bar at 14:30, and each day has its auction. One bar is as long as those that are asked: the
bars of the run, or those of a feed beside them that has the print. If the next bar comes
within that time, the one at the close is late trading and stays out. So does every such bar
once the data have shown trading outside the hours: an early bar, or two in a row behind a
close. Requests, `time("D")` and a chart of days, weeks or months that the run joins go by
this, and so does `session.islastbar` at the close of a day. In a live run the bar in front
of that close can't see the auction yet and goes by the days before (@ref live_surface). A
day that the list of all trading days names holds every bar up to its close, also one inside
a break.

One early bar is enough, such as a single one at 08:00, and so are two in a row behind a
single close, such as 16:00 and 16:05 in a file of five minutes. From there on each requested
day ends with the last bar before its close, and a bar at a close or in front of a break is
in none. Take these bars out of the data, or announce the prints, and the later days have
them again. A bar that stands alone behind a close does no such thing. If the auction of a
single day comes at 13:33 in a file of one minute or of three, that day ends with its last
bar inside the hours, and every other day has its own auction.

Round the clock, as on `1700-1700`, each day opens where the one before it closes. So a
bar is the print only in front of a date without trading, such as a Saturday: the one at
Friday's close belongs to Friday, to its week and to its month. A chart of single days
gives it a bar of its own all the same, and so does a request for `"D"` on that chart.

A live run can't know yet what follows. It takes a bar at the close of a day for the
print. If the day before had one, the day waits for its own, and ends with the next day's
first bar if none comes. A day without its print costs the next one its own as well. In front
of a break, and at the end of a week round the clock, a bar is the print only if the feed has
announced its prints (@ref streaming). Until then a requested
day, week or month of the live run lacks a print that its backtest has, and the run warns of
the first one (`live_input_at_a_close`). If your feed sends one in front of each break, set
`closing_prints` to 2, or `all`. With a feed that has announced its prints trading outside
the hours doesn't matter.

A day that closes early goes by the same rule, with two differences. A feed without late
trading can go on behind an early close. So the bar at that close is the print only if
no other one follows before the hours open again, however late it comes, and if the day
before ended with one or the feed has announced them. And where only the list of all
trading days names the close, `session.islastbar` stays on the bar before it.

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
run. List all days off in `session_holidays`, and it shows as over history. A `"1440"`
request counts minutes and holds every bar. The electronic hours of a future are
its `regular` ones on TradingView, so give the chart of a future that kind.

The session words go by the `regular_hours` of an `extended` chart or symbol, too.
`session.ismarket`, `session.isfirstbar_regular` and `session.islastbar_regular`
speak of these hours, `session.ispremarket` and `session.ispostmarket` of the
trading before and behind them. A bar is told by its opening: an hourly bar of
09:00 is still an early one, and the first regular one is that of 10:00.
`session.isfirstbar` and `session.islastbar` take in every bar of the chart.
Without `regular_hours` every bar in the hours of such a chart is in the market. On a
Saturday that trades, the words hold as on any other day: at the usual times, or as
`session_corrections` lists it, also if the hours name their days and leave it out.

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
evening behind them is Tuesday's. The Saturday's week and its month stay its own then, and `2D`
and longer counts take it in. A live run counts Friday's evening for Tuesday until the Saturday's
first bar by day comes, and that changes no bar that is already out. To give
it such a day beside a Monday that trades, put it on the list of all trading days
(`symbol_calendar_days`), or list its hours, its night included, and name the days off, as below.
If you say nothing, it is Monday's. The
exchange's own daily bars (`strategy_set_native_security_feed`) say it for the requests beside
them: without a bar for that date Monday's bar holds it, and with one the date is a day of its
own. On hours that name no days a chart that the run joins follows such a bar, too. Where the
data end with the Saturday and the file's last bar is stamped on Friday's evening, nothing
says yet whose bar it is: it is Monday's on a chart of days, weeks or months, and the
Saturday's own on a shorter one, also inside another request. If the file goes on behind the
data, its next bar tells it. If it ends before that evening, it says nothing of the Saturday, and
that is Monday's. If the days ahead of the last Saturday were off without a word to the run, the
night in front of them counts by the hours for the first of these. So with lookahead a requested
week or month can show the last prices of such data too early, and the run warns of it
(`bars_on_unnamed_day`): let the data go on up to the next trading day, and nothing is open any
more. A chart of days, weeks or months that the run joins from shorter
bars ends with such a Saturday wherever this has a day of its own, so it has the bars of a
request. A chart of the
exchange's own daily bars can hold one for such a Saturday, stamped on Friday's evening as
Monday's usually is. The chart keeps this bar, and the time of the next one tells of it: that
one opens before Monday's close. So each of the two closes on its own date, `time("D")` opens
Monday's with the evening behind the Saturday, and another symbol shows no price from behind
the Saturday's close. But the date is still Monday's: `time_tradingday`, `2D`, the week and
the month count the Saturday's bar with Monday, also on a chart of weeks or months that the run
joins from such bars. A chart's own week or month that opens behind the Saturday's close leaves
that day of an auxiliary feed to the bar before. If Monday is off, a stamp at midnight tells it
by its date, and the Saturday counts as if the run had listed it with the usual hours. What
the run itself lists for that date comes first. The last bar
of a file and the newest one of a live run have no next bar, so the hours decide as for
Monday's, and a live run has to be told of a Saturday that is still to come. Bars before
the open or after the close stay out of all of these, as on a Tuesday. Hours that run
over midnight follow the same rule: with `1700-1600:23456` the bars from Friday 17:00 to
Saturday 16:00 are Saturday's day, and those between Friday's close at 16:00 and 17:00 are in
none. A week or a month that shows the exchange's own bars
(`strategy_set_native_security_feed`) ends with the last chart bar that these cover, so no
script sees a price before its chart has it. If the run lists a date as off that trades all the
same, the price tells: a bar on file that closes with the last trading of that date ends there
without lookahead, and any other one with the day before. A live run doesn't know such trading
ahead and goes by the list. If the run's bars fill all of the usual hours of such a date, or a week
or a month ends with its daily bar, the run says so once (`whole_session_on_day_off`). So it does
beside several days, such as `2D`, if the date has a daily bar: their count leaves it out. Take the date
off the list if the exchange counts it as a trading day of its own. If it counts that trading for the
next date, as futures markets do with a holiday's short session, leave the date on the list. The
exchange's own daily bars, each a whole trading day, show which it is: they have one for the date in
the first case alone. Days that a midnight cuts have one in both. A file can also have a bar without
volume for a day off on which nobody trades, or for a Saturday: a flat one, or one that repeats the
four prices of the bar in front of it. That date is no day, and the run reads the file without this
bar. The wrong choice can make a request
show a price too early, mostly without a warning. If one still comes too early with the date off the
list, hand in whole trading days stamped at their openings. On a chart of days whose bars
and weeks are cut at the same midnight, the stamps tell it, also with lookahead. With a night apart
from the day, the exchange counts such a Saturday for the next week, and the week before is over on
Friday. A file can count it for the week before all the same. A chart of weeks that the run joins
still ends with Friday then, and a request for that week shows it with the next chart bar.
The run says once which date it met
(`bars_on_unnamed_day`). List the date
with its hours in `session_corrections`, beside all days off and all days that close early, and it is a
trading day for good, also for
`time_tradingday`, which goes by the named days until then. `session.ismarket` and the other
words of the session don't need that: on such a date they are those of any other day.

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
day (@ref live_surface). A symbol without them keeps 04:00 and 20:00 local time, and goes on behind
20:00 as long as two days of its bars have shown.

The hours hold from Monday to Friday unless the text names its days. A date
given to `strategy_add_syminfo_session_holiday` has no session, unless a
session correction makes it a trading date.

A date can have hours of its own, from
`strategy_add_syminfo_session_correction` or from the list of all trading days
(`symbol_calendar_days`). The word that has the chart's own hours then has
those of that date. The other word ends as much earlier or later as the chart
does: if a regular chart closes at 13:00 instead of 16:00, `"extended"` ends at
17:00 instead of 20:00. The word `DAYOFF` in the place of these hours makes the date a
day off. If they can't be read, the run is refused, and the message names the date.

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

With no hours behind the slash, or with the word `DAYOFF`, nothing trades up to the next date:
`0930-1600#20240318/#20240401/0930-1600` is closed from 18 to 31 March 2024.
A text whose last date has no hours isn't taken: leave that date out, as a run ends with its
bars. Nor is one in which the part of a date or of some weekdays can't be read, such as
`20251128/0930-13oo`: the run is refused, and the message names the part as you wrote it.
In the script's own text, as in `time("", "0930-1600:2345|0930-13oo:6")`, nothing trades on the
days of such a part.

`time("60", "regular")` and `time("D", "regular")` count from the opening of
the regular hours and read na outside them. A week or a month reads the
opening of its first session that takes place, on every bar, inside the hours
or not. It begins when its first weekday opens, even if that day is a
holiday, and then reads na until its first session opens. The same hours
written in the call, as in `time("W", "0930-1600")`, know no holidays and no
early closes.

TradingView reads the hours that a call writes itself part by part, whatever their order: each
part belongs to the date on which it ends by its own spelling. `1500-0500` ends on the next date.
`1500-0000` and `1500-2400` end with their own date, and `1500-2900` still belongs to it at five
in the next morning. So a night in one part and the same night in two, as in `1500-0500` and
`1500-0000,0000-0500`, are two different days. A text of several windows that names no days counts
Monday to Friday, as on TradingView; for a market that trades at the weekend write `:1234567`
behind it.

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

A time zone beside an empty session, as in `time("D", "", "America/New_York")`,
reads the symbol's usual hours in that zone, as if the call had written them.
On a market that never closes that is the day from midnight to midnight in New
York. Such a call knows no holidays and no early closes either, also in the
symbol's own zone: on a day that closes at 13:00 instead of 16:00,
`time_close("D", "", syminfo.timezone)` is 16:00 and `time_close("D")` is 13:00.
Only hours with a night apart in front of the day, such as `1500-0500,0845-1345`,
stay on the symbol's own clock there, whatever zone the call names.

For a requested symbol, set the same two keys with
`strategy_set_symbol_facts`. The same call takes its holidays
(`session_holidays`), the hours of single dates (`session_corrections`) and
the list of all its trading days (`session_calendar`). That list replaces the
symbol's trading days whole: one
`open_ms,close_ms` pair per line, in order and without overlap. With it, a
trading day that begins on a holiday and ends on the next date is one day for
its daily bars and for averages that begin anew each day. An empty text takes
the list away. The form of the chart's own list, `symbol_calendar_days` and a
name for each opening and close, sets nothing for another symbol. A request
reads the hours of its own symbol, never those of the chart. The bundled
runners take the two keys for the hours as well: in the chart's `--syminfo`
file, in a symbol's `syminfo` of the `--symbol-feeds` index, and in the
`runtime_overrides` of `scripts/run_strategy.py`.

On each chart bar the site sees the **last bar of the other symbol that has
closed by the chart bar's close** (`lookahead_off`) or **that opened by the
chart bar's open** (`lookahead_on`). The chart bar's own times count, whether the
chart's bars came in as they are or are cut from finer ones. A bar of a day or longer that
is stamped at midnight carries only a date, the chart's as well as the other symbol's: it
stands for the opening of that date's trading, by the hours, the days off and the list of its
own symbol. When Tokyo opens on a Monday, New York's Monday has not begun, and a request
with lookahead shows New York's Friday. An array of `request.security_lower_tf` begins at that
opening, too, not at midnight. A chart of days that is given early and late trading,
such as `0400-2000`, opens at 04:00 there; the other symbol's days open with its regular
hours, if you give them. A symbol without hours keeps its stamps, and so does one whose market
opens at that very time: midnight UTC is 19:00 in Chicago's summer. Some files have days that
really run from midnight to midnight UTC, and only the end of each bar tells their stamps from dates.
So beside a
chart whose own bars have real times, such as those of an hour, a bar of the other symbol opens at
the later of the two, its stamp and the opening of its date: yesterday's close, `close[1]` with
lookahead, never comes before yesterday is over. If the stamps are dates and the market opens on
the evening before, the new day shows only from midnight on there. The run warns of it once
(`other_symbol_stamped_late`), unless the file shows that it is cut there. To have it from the
evening on, stamp the days at their openings, or hand in the end of each (`time_close`). Days that
end ahead of the next opening are whole ones, and each then opens with the trading of its date, also
beside such a chart. So does a week, a month or a bar of several days that begins with a day on file.
Where one of these opens at another price than the day with the same stamp, their own file is cut at
that midnight, and each of them shows from its stamp on.
Hours with a night apart from the day, such as `1900-0745,0830-1320`, don't say on which evening a
Monday opens, and behind a day off its night may not trade. There a Monday shows from Sunday's
evening on, and the day behind a day off from its stamp on. If the bar in front ends with a night,
the date of that night was off by day. Then the next day opens by day: at 08:45 beside
`1500-0500,0845-1345`. The ends say nothing of a stamp at the
midnight of a third place. Midnight can also lie in a pause behind the night, as that
of UTC does beside `1500-0500,0845-1345` in `Asia/Taipei`. Without the end of each bar nothing tells
there whether the day begins behind the pause or with the night in front of it, and the run warns,
too. A file can also cut its bars while the hours of the other symbol are shut, such as at midnight
of a Sunday. Such a bar opens when they open next. A stamp at an hour at which they open or close is
the bar's own, on a Saturday that trades, too: a share's day stamped at 16:00 shows from its close
on. So a day that is stamped at the close in
front of it, such as 17:00 beside `1800-1700`, shows from there on, too. On a chart that trades in
this pause the script sees it before its market opens, and the run warns of it once
(`other_symbol_stamped_early`). A chart bar of a day or longer is over before the script sees it. So
there the run warns only if a whole one lies in the pause, such as a Saturday's on a chart round the
clock. Stamp the days at their openings to have each only from its opening
on. Hand in the end of each bar. It tells a cut from a date where a night lies ahead of a pause, as in
`1500-0500,0845-1345`. If the days of the other symbol are on file beside its weeks, months or bars
of several days, each of these opens with the first of its days there. So a holiday at its beginning
that you have not named shows no price ahead of its time. If the hours have no session between the
stamp of such a bar and that day, as over a weekend, the bar opens with the session of the day, also
where the day is stamped later, as at the midnight of a third place.
Only inside a request for a week or longer
that looks ahead, too, such a bar shows from the opening of that one on, and the run warns of it once
(`other_symbol_beside_unlisted_day`). A day off can also lie inside a bar that is
cut, as Christmas does in an index cut at midnight UTC. Where the market trades across the cut, each bar begins at the end of
the one in front. If one does not, its session has not traded up to there, and the bar opens with
the next session. That needs real ends, hours without a night apart from the day, and twenty bars
in front that touch. A symbol with too few trades can have such a bar up to a day late then, never
early: stamp its days at their openings. The first daily bar of another symbol's file shows from the
hour at which its market opens on that date. If that symbol's data begin later on the date, as with a
night session, a request with lookahead shows this one bar too early up to then, once in a run. Let
that symbol's file begin a day ahead of the chart. A chart bar of a day or longer can itself come behind a day
off of its own market. Its stamp doesn't tell then at which hour it had its first price. So it
already shows a bar that waits for the end of a day off, if that one opens inside it. No calendar
is guessed for the other symbol, so a daily bar that closes after the chart's session close
is seen one chart day late, as TradingView sees it.

Stamp the other symbol's days, weeks and months at their openings and give each its own close,
in a file as the column `time_close`. Without that column a day that is stamped at its opening
ends with the hours that you give for the symbol. A short day that you name ends with its own;
one that you don't name shows a bar late on a chart of hours. A day that opens on the evening before
can hold the night in front of a day off, or the trading that the exchange joins with it. The file
has no bar for that day off, so such a day ends with the last date ahead of its next bar. If you
name the day off and its night didn't trade, it ends with its own date. A close of exactly 24
hours that a file names itself can't be told from a missing one, so the day ends with its date's
hours, too. A bar within the day ends with that symbol's hours, too, if it opens where they begin
one: a share's last hour of `0930-1600`, stamped at 15:30, is over at 16:00. Any other bar without a
close lasts its whole timeframe from its stamp on. That is right for a
market that never shuts, but a share's day then shows too late, on a chart of days by a whole
day. So does every bar of a file that is stamped at the closes, since each counts as one that
opens there. A whole day of `0400-2000` that is stamped on the evening before, such as at 18:00 or
at London's midnight, ends too soon: it shows its close one or two hours too early. Beside a chart
whose days open on the evening before, a bare date isn't enough, either: with lookahead the other
symbol's day then shows one day late.

The site's expression runs on **every**
bar of the other symbol, in order, so its history offsets and indicators run over that
symbol's own bars; inside it `bar_index`, `time_close` and `syminfo.*` are the other
symbol's. `gaps_on` reads na on a chart bar that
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

### A day off or an early close that nobody told {#untold_close}

Without lookahead, a chart bar shows what the other symbol has closed by the time at which the
chart's own market closes. On most dates that is the usual close. On a short day it is earlier,
and a price from behind it is one that nobody could know in that bar.

The run knows such days from you: from `session_holidays`, `session_corrections` or the list of
all trading days. A file that stamps each day at its close shows an early close by itself, too. One
that stamps each day at the last close in front of it shows days off as well, if other bars, such as
the exchange's own weeks or months, tell the run that it does so. A week or a month that the run
joins from these days ends with the last of them. Beside any other file a week or a month whose last
date has no bar can be over with the day before, too: on hours with a night apart, such as
`1500-0500,0845-1345`, the other symbol then has at most the night in front of that date and none of
its day, so its market was closed as well. That night counts for the next date that trades. On any
other date the run takes the usual close. It warns once and goes on:

- `other_symbol_beside_daily_bars`: the chart's bars last longer than an hour, as those of days,
  weeks and months do, and the run was told nothing about its days. Such bars don't show an early
  close.
- `other_symbol_beside_unlisted_day`: the chart's bars are shorter than a day or joined from shorter
  ones, and on some date that nobody told the data stop an hour or more before the usual close. The
  warning names the first such date. It comes on any chart if the script asks for the other symbol
  inside a longer request of the chart's own symbol, such as a day: that day was over early, too.

If an order can fill in the same bar, as with `process_orders_on_close` or
`calc_on_order_fills`, the warning says so: a trade of such a day may have used a later price.

So name each day off in `session_holidays` and each short day with its hours in
`session_corrections`. Name all of them: on daily bars, a run that was told of one day doesn't
warn of the others.

A date in `session_holidays` names the trading day whose last part ends on it. With a night and a day
session that is the date of the day session. For a market with the hours `1500-0500,0845-1345` that
was shut on Thursday, 10 October 2024, it is `20241010`: the day session and the night in front of
it. It is the same with the day first in the text, `0845-1345,1500-0500`, because a night ends on its
trading date wherever it stands (@ref native_engine, "Session strings"). Up to 2.0.2 that text had
the night behind the day session. The same day off was `20241011` then, and a Friday off had
Monday's date. A run that is told dates beside such hours says so once, in the warning
`dates_named_by_day_session` (@ref report_schema).

Where both symbols have the same hours in the same time zone, `other_symbol_beside_daily_bars`
doesn't come, because such markets mostly close together. If only yours was closed on a day, or
closed early, name that day all the same.

Without lookahead nothing warns of such a day where the chart's hours are `24x7`. If you never give
the chart's hours, the run takes these (`symbol_facts_by_default`). Each day of the chart then goes on
to midnight in the run's time zone, UTC if you never gave one, and shows the other symbol up to
there, hours behind the close of your market. On a chart of single days the run warns once
(`other_symbol_beside_daily_bars`) where the files show both: your market is shut at night and at
weekends, and the other symbol trades through that midnight. A file of a few weeks doesn't show it,
and some markets never do. So give the hours (`session`) and the time zone (`timezone`) in any case.

With lookahead the days off of the other symbol count instead, because each of its days shows from
its opening on. A night that trades ahead of its day lies in the evening of the date before, and a
file that is cut at midnight begins its days inside such a session. If that evening belongs to a day
off, nothing may have traded in it, and the script sees the next day before its first trade. The run
opens such a day with the next session where the file shows that the market was closed, and else at
its stamp. That can be too early, or too late for a symbol that trades rarely. So the run warns once
(`other_symbol_beside_unlisted_day`) and names the first date on which that symbol's hours are open
and its file has no trades. A week, a month or a bar of several days counts as well if its stamp is
only the date behind such a day. Name the days off of that symbol, too, in its own
`session_holidays`, or
give it the list of all its trading days (`session_calendar`). Where the market opens and closes on
one date and each day is stamped at its opening, a day off moves nothing, and nothing warns.

### Bars that carry the time of their end {#stamped_ends}

The time of a bar is its opening: the hour from 10:00 to 11:00 has 10:00. A file of minutes or
hours can give each bar the time of its end instead. Then every chart bar sees the other symbol
one bar ahead, with or without lookahead, and the results can't be trusted. On hours that have a
close the run sees it, since no bar has the time of the opening and one has that of the close.
It warns once (`bars_stamped_at_their_end`) and goes on.

Give each bar the time of its opening: take its own length off. The last bar of a day can be
shorter than the others, and so can the bar in front of a break. On `0930-1600` with bars of
60 minutes the day's last one ends at 16:00 and began at 15:30.

On a market round the clock the times don't show it. Only the prices of an auxiliary feed do
(#strategy_set_aux_security_feed), there and on any other hours, also without another symbol: a
bar closes with the finer one that ends at its time. Without such a feed look at your file
yourself: bars from midnight on begin at 00:00, not at the end of the first one.

### Days cut at the midnight of another place {#days_cut_elsewhere}

The exchange's own bars of days, weeks or months (`strategy_set_native_security_feed`) can come
from a file that another place's midnight cuts. For Taiwan and Hong Kong that is 16:00 UTC, which
is inside the trading hours of a share in New York and of any market round the clock. Such a day
goes on in the next date of the market. Where the prices of the run's own bars show the cut, each
bar lasts from its stamp to the next one, as said above, and without lookahead none shows before
its last price was there. Where a file stamps its weeks or months on the last date of the one
before, as at 16:00 UTC, each counts for the next one and is over with it at the latest. A file can
also hold the market's own days and only write their dates by that place's clock. Then Friday's bar
is stamped on Thursday at 16:00 UTC. Such a stamp can also lie between two sessions, as the midnight
of Sydney does ahead of 9:30 in New York, or behind the opening of its own day, as that of Chicago
beside `1700-1700`. It can lie in the last hour of the day before, too, behind the opening of that
day's last row. Beside rows shorter than a day the opening prices show it, and the run reads each
bar for its own date. On a chart of the file's own days the weekdays of the stamps do, as said above.

Beside rows shorter than a day the run can tell a file that is cut: a bar opens at the price of the
row at its stamp and has the volume of all rows up to the next stamp, or it has the opening price
and the volume of the next date. Without volumes, or with the same one for every bar, it takes three
bars with the same four prices, or two with a high or a low that only the rows behind the next
opening have reached, if most of the bars that can show this do. A
single day with an odd stamp, such as a date with an opening of its own, tells nothing. In a short
file, where days off and missing rows lie between all the bars stamped at the cut, two of them are
enough if the bars in front of these have the volume of just the rows up to there. Or most of
the bars with one time of the day, and at least three, open at the first price of another trading
day than the one for which the run counts them, or of the same one ahead of the stamp. The run reads
these by their dates, unless the stamps can't be midnights of one place. And it counts a bar for the
day before only if the bar holds all prices of that day. Weeks and months that are stamped on the
last date of the one before needn't be three. There two prices together tell it: the bar opens at the
first price behind that date, and the bar before closes at the last one on it, or the bar lacks
prices that this date has behind the stamp. Where the exchange has closes of its own, two weeks or
months stamped at a midnight inside the trading hours tell it: they open at the price of the row at
the stamp and not at that of the session's first row. The run reads any other such file by the
market's own hours, and so one of several days, weeks or months, such as `2D`. A bar shows when
these hours end then, and its last price can lie behind that: a day comes up to a day too early,
over a weekend up to three days, and a week or a month up to its whole length. The run warns of it
once (`days_cut_elsewhere`) and goes on. A cut file can have openings and closes of the exchange's
own, as from its auctions. The run then reads it by the hours, too. If its volumes, highs and lows
are those of the rows up to the next stamp, the warning says that the volumes show the cut. There
are two ways to mend it:

- Leave the file out. The run makes its days, weeks and months from the chart's own bars.
- Cut the file where the market's hours open, and stamp each bar there: 09:30 in New York for
  `0930-1600`, 17:00 for `1700-1700`, midnight for `24x7`. The warning names that time, and for
  a file of days how many hours early a price can come, or how far a stamp lies from its opening.

The run sees such a file by its own stamps. A file whose rows all lie in summer time or all in
winter time can't show it: hand in the exchange's own days.

The file can come from another source than the rows. Then no price of it is one of theirs: each lies
some ticks beside them, or all lie beside them by about one distance or one factor, as in an adjusted
file. Then the shape of each bar says it. The run lays it beside the rows from its stamp to the next
one and beside those of the market's own days around that stamp. At least five days have to lie
clearly nearer to one of these than to all others, and three of four of them have to agree. Weeks and
months on file go by its days. But where the stamps lie in a pause between two days, the days are the
same ones either way and tell nothing of the weeks and months. Without days on file at least five
weeks or months have to be clear, and all of these have to agree. A request shows the file's own
prices all the same. Where the shapes say nothing, as on a market that hardly moves, the run reads
the file by the market's own hours and warns of it once (`days_cut_elsewhere`). With fewer than ten
days, seven weeks or four months on file too few bars can be clear, and there it doesn't warn each
time. If such a file isn't cut where the market's hours open, leave it out.

A file of months, each stamped at the close of its first day, can show a month's close weeks too
early beside days that are cut elsewhere, mostly without a warning. Hand in days that begin where
the hours open.

Somebody can make weeks and months of the exchange's days by the dates on which these open, as
pandas does from one Monday's midnight to the next. Where a day opens on the evening before its date,
such a week begins with the Tuesday and ends with the next Monday. So its last price can come from
behind the week for which it stands, and other weeks come late. Beside rows shorter than a day the
run knows such a file by the prices with which its bars open, and it warns (`days_cut_elsewhere`).
Put the weeks and months together by the trading dates, or leave them out.

On hours with a night apart from the day a midnight inside or beside the night can cut the file. If
its openings and closes aren't those of the rows, the run may not see it, and a price can show too
early without a warning: mostly by some hours, for a week by up to three days. And if you gave one
date an earlier opening (`session_corrections`) and the file is cut at 00:00 UTC inside that evening,
the bar of the day before shows its last price some hours too early. Hand in a file that begins
where the hours open.

Some files cut their days at 21:00 UTC all year, as for currencies and spot metals. Beside hours such
as `1700-1700` in New York that is an hour ahead of the opening in winter. On a chart within the day,
or of days made from it, the exchange's own weeks and months can come late beside such days: without
lookahead a request for `"M"` shows December's close until the end of February, and the first week of
the year can come a week late. The value is an older one, never one from the future, and no warning
comes. Hand in days that begin where the hours open, or leave the daily file out.

Where the hours leave no close between two days, as `24x7` and `1700-1700`, a bar that is cut lasts
from its stamp to the next one. So there the run warns of a cut file of several days, weeks or
months only if the chart goes on behind its last bar.

Weeks and months on file can be cut some hours behind the opening of their first session, such as at
00:00 UTC beside `1700-1700`. Each of them then goes on into the next session, and most neither open
at the price of their first day nor close at that of their last one. That shows the cut to a run on a
chart of days: each week or month comes with the day in which it ends, and nothing warns. A chart of
weeks or months that the run makes of days leaves such a file of its own timeframe out, and a request
for it shows the chart bar itself. On a chart of hours the prices of the rows show it: such a bar closes
at the last price ahead of the next stamp, and the next bar opens with the row there. On a chart of
days a file whose prices come from another source shows it only if at least three of its bars go on
into the next session. Else each week or month comes with its own last day.

A cut between a night and its day does the same, as 00:00 UTC at UTC+8 beside
`1500-0500,0845-1345`: a week still has the night of its Friday, which is a part of Monday's day on
the chart. On a chart of days the run sees such a file as soon as a stamp of it divides the high of a
day from its low. A file of a few weeks or months may never do so. Then each of them comes with the
day in front, and it can show the price with which the night behind that day ends. The night in front
of a day off that nobody told is a part of the next day on the chart. A week or a month that has it
comes with that day.

The run's own days can be cut like that, too, as at 05:00 UTC beside `1500-0500,0845-1345` in
Taiwan. The run counts each day for the session that holds its stamp. So a week that it makes of
these days ends with the one from Friday at 13:00 on, and with a price from Friday's night, which is
Monday's.

The exchange's own week beside such days closes on Friday at 13:45, inside the day from 13:00 on.
The next week begins in that day, too, and can have its stamp. The run takes the first one as over
with the day before then, so without lookahead a chart of days shows its close 45 minutes too
early. Beside `1700-1600` in Chicago and days cut there at 23:00 it is a month that begins in the
middle of a week, and 17 hours. If the prices show it, the run warns (`days_cut_elsewhere`). Hand in
days, weeks and months that begin where the hours open.

On a chart of several days, weeks or months the exchange's own days can be cut like that, too, as at
00:00 UTC beside `1700-1700`. The last of them in a chart bar goes on into the next one. So on most
bars a request for days shows a price from the first two or three hours of the next chart bar, also
without lookahead, and nothing warns. If the file has a row of its own for Sunday's trade, nearly every
bar does so, and a bar that ends on a Friday shows that row, about 50 hours early. A chart of weeks can
show it, too, with some files that have such a row. Hand in days that begin where the hours open.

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
16:30, and an array of 5 minutes has twelve elements there. Only the print at the close of
a day, a single bar at the close itself, makes none of its own. Where the hours go on for its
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
cmake --build build --target strategy_tutorial_mtf_htf strategy_tutorial_mtf_ltf -j 4
python3 tutorial/run_mtf.py
```

Expected (excerpt):

```
Table A — script_tf sweep, fixed input (HTF .so)
 script_tf  in_s  sc_s ratio agg?  in_bars  sc_bars  trades    net_pnl
        ""   900   900     1    0      672      672       9     -48.95
      "15"   900   900     1    0      672      672       9     -48.95
      "60"   900  3600     4    1      672      168       5      -8.35
     "240"   900 14400    16    1      672       42       0      +0.00
```

These are the numbers of the tutorial's made-up prices.

## See also

- @ref timeframes — TF strings, auto-detection, calendar vs ratio aggregation.
- @ref magnifier — the path inside a bar for fill resolution.
- @ref tutorial_macd — single-cadence baseline this tutorial extends.
