# Changelog

Notable changes to pineforge-engine. Earlier releases are summarized on the
GitHub releases page. From 1.0.0 the version number follows semantic versioning
over the surfaces the [public contract](docs/pages/public-contract.md) lists.

## Unreleased

## 2.1.0 — 2026-12-26

- **Where the same script on the same bars gives another result than with 2.0.2, or where the run stops now.** The lines below say each in full. What is worse or slower than in 2.0.2 stands at the end, under "Still open".
  - The run stops now, and says why, where 2.0.2 went on without a word. What helps with each stands at the end, first under "Worse or slower than in 2.0.2":
    - A price file with times that aren't in milliseconds, or with days alone, such as `20251201`.
    - A price file with a row that has more or fewer cells than the header has names, with a quotation mark that is never closed, or with two columns of one name that differ.
    - A chart with a price of 0, unless you say that its market trades there (`trades_at_zero`).
    - `closing_prints` in the file with a symbol's facts as a text that is neither a number nor `true`, `false`, `last` or `all`, in a backtest as well.
    - `pineforge-live` on a chart of minutes or hours, on hours with a break, with `closing_prints` as `1` or `true`: its start asks for `last` or `all`.
  - Read now, where 2.0.2 refused the file with a message such as `bar 14 closes behind the opening of the next one`: the exchange's own days, weeks and months beside the chart (`own_feeds`). The run says that 2.0.2 refused it, and why (`file_refused_before`). Such a file can still show a bar too early or too late, so compare a few bars.
  - Days, weeks and months, by what the file holds:
    - A bar stamped where a break inside the trading day begins, such as 12:00 on `0930-1200,1300-1600`, and no trading that goes on behind the day's close.
    - A bar at the close, such as the closing auction at 13:30 on `0900-1330`, and one more that comes a good while behind it, such as 14:30, or an auction that came late on a single day.
    - A bar at the close of a day that ends early, such as 13:00 on a half day of `0930-1600`, if the day before ended with such a bar as well: requests of 45 to 240 minutes on that day.
    - A bar at each close or break, beside a list of all trading days (`symbol_calendar_days`) or on hours joined by `U`: requests of minutes that the close or the break cuts short.
    - A bar at the close of a holiday whose session the next date has in its hours, such as `1700F2-1200F1,1700-1600`: bars of 300 minutes, and of other lengths that don't divide a day.
    - A day whose last bars are missing and whose bar at the close is there: a request of minutes that the script makes while it runs.
    - A bar at Friday's close on hours round the clock, such as `1700-1700`: Friday's day, its week and its month, and so all bars of a chart of `2D`.
    - Data that end with a Friday, on hours such as `1900-0745,0830-1320`: the last bar of a chart of two or three days made of minutes.
    - No bar on the last day of a week or a month, as while a share is halted: requests for `W`, `2W` and `M`.
    - A chart that the run joins from bars of several days that are stamped at their ends, such as `4D` from bars of `2D`, on a market that trades round the clock: requested days, weeks and months, some of them too early. The run says so (`days_stamped_at_a_close`). Stamp these bars at their openings.
    - Weeks from a file, on a market that trades from Sunday to Thursday, if the hours name the days or the run has the list of all trading days: requests for `W`.
    - The exchange's own files beside the chart that date each bar by its opening, without a time, and a daily file with an empty bar for a day off.
    - Weeks or months from a file, beside a date behind a day off that you have named with an earlier opening than usual: requests for `W` and `M` on a chart of days.
    - Days that are stamped where the evening opened earlier than today, as Osaka's before November 2024: requests for `W` and `M`, and charts of weeks and months made of such days.
    - A chart from a daily file that stamps each bar at its close, if nobody told the run the chart's timeframe: `3D` on nearly every bar, `W` and `M` on some.
    - A chart from a file of `2D` or `3D` bars on hours round the clock, such as a coin's, beside the exchange's own daily bars, if one of these files stamps its bars where they end: requests for days, weeks and months.
    - A chart of days or longer made of shorter bars, beside the exchange's daily bars, if the market closes inside one of the shorter bars: requests for `D`.
  - Days, weeks and months, by the hours that you gave:
    - Hours that are written with the day session first and a night over midnight behind it, such as `0845-1345,1500-0500`: each day, week and month, and the dates of `session_holidays` and `session_corrections`. The trading day begins with its night, so in a live run that begins inside a trading day an order that waits for the day's opening fills at another moment. With the night first, `1500-0500,0845-1345`, nothing of this moves.
    - Hours of several entries, or hours that change from a date on: a Monday that opens on its Saturday, a Saturday or a Sunday that trades, named or not, and the week and the month around it.
    - On such a Monday that already trades on Saturday, also where its date was told these hours: the bars of 120 and 240 minutes above all, the time at which such a chart bar closes, a print at the end of such a part, a month that begins with this Monday, and the end of data that end with it.
    - A date whose own hours, told in `session_corrections`, begin on an earlier date, open late or count the bars from another time: its day, the week and the month around it, and requests within the day that are read from the exchange's own file.
    - Days off that nobody named at the beginning or the end of a month or a week, on hours that open a day on the evening before.
    - A month or a week that begins with a day that trades in its evening alone, or with a Saturday or a Sunday that trades.
    - A holiday that you named and that trades all the same, on a chart from a daily file beside the exchange's daily bars: the weeks around it.
  - The first and the last bar of a day, and what a script does with `session.islastbar`, `session.isfirstbar` and `session.ismarket`:
    - A share in New York whose file has a few bars beside the hours, such as one at 16:05: every day keeps the last bar of its hours as its last one, and such a bar has no flag.
    - A market whose late trading goes on behind 20:00, such as Germany up to 22:00, if nobody told `extended_hours`: the last bar is the one ahead of 22:00, and `session.ispostmarket` is true up to there.
    - A chart with late trading, if nobody told the run of it (`session_kind`), a short day on such a chart, and `session_kind` `extended` without `extended_hours`: the day's last bar.
    - Bars of an hour that lie over a lunch break told by a comma, such as `0900-1130,1230-1530`: the first bar of the afternoon is the one that holds its opening, at 12:00.
    - Hours joined by `U` with the day session first and the night behind it, such as `0845-1558U1700-0612`: the first bar of a day is the night's, at 17:00, and the last one is the day session's.
    - Hours that name their days and have a night in front of the day, such as `1900-0745,0830-1320:23456`: the night in front of a Monday is in the market, with its first and its last bar. A script that trades only while the market is open trades there now.
    - A Saturday or a Sunday that the hours leave out and on which the bars trade: the flags are those of any other day.
    - `strategy.risk.max_intraday_loss`, `max_intraday_filled_orders` and `max_cons_loss_days`: their day begins with `session.isfirstbar`, as before. So on these charts they can count from another bar, also in a script that reads none of these words.
    - `session.islastbar` in a request for another symbol within the day, on a day that ends early and that only this symbol's own daily file shows: no bar has it.
    - A request for another symbol within the day, on hours whose Monday begins on Saturday, such as `0900-2300:3456|1000F2-1900F2,1000F1-1900F1,0900-2300:2`: that symbol's weekend is in the market now, with the first and the last bar of each day.
  - Requests:
    - A range without warm-up bars whose first whole bar opens on a later date in UTC than the range starts: days, weeks and months up to the first whole one.
    - Minutes or hours beside the exchange's own file of that length, where the file cuts its bars at other times than the run: on days that open late, close late or trade in a break, and where the market opens at half past and the file is cut at whole hours. With `lookahead` and `[1]` as well.
    - Another symbol from a file without the column `time_close`: its day in front of a day off, and the last bar of its day in requests of minutes or hours.
    - Another symbol with `lookahead`, if the run has the list of all its trading days (`session_calendar`) and its file stamps the bars at midnight: when its days, weeks and months open.
    - A request whose timeframe is known only while the script runs, beside the exchange's own file: on the last chart bar of the data, and behind a day off for which that file has a bar.
  - What a script reads and sends:
    - `syminfo.mintick`, `math.round_to_mintick()`, `strategy.default_entry_qty()` and the open profit, on a symbol whose facts have `pricescale` and `minmove` and no `mintick`.
    - `ta.percentile_nearest_rank` with a missing percentage, `ta.percentrank` that doesn't run on every bar, and a number divided by `ta.highestbars()` or `ta.lowestbars()`.
    - A trailing stop at prices below zero, and margin calls beside `strategy.risk` with `close_entries_rule = "ANY"`.
    - Texts alone: numbers under a pattern without a point, dates before 15 October 1582, and the comment of a fixed stop beside `trail_price = 0`.
  - Live runs, wherever they parted from their backtests. The part on live runs below has all of it; these change what a run does with the same feed:
    - A price at or below 0, as some feeds write it where nothing traded: such a bar or trade is time without a trade.
    - Single trades: at which price a limit that has waited is booked, and that no order goes back to a bar's opening to which no trade has gone back.
    - Bars finer than the chart's, where the strategy requests a timeframe that isn't a multiple of the chart's, or a day, a week or a month beside early and late trading.
    - A chart of weeks or months made of finer bars, with hours that name no days, such as `0930-1600`: a week comes with Friday's last bar, and no longer with the first one of the next week. Where a Saturday or a Sunday trades, that day is no longer in the week if nobody has named it, and the run says so (`bars_in_no_chart_bar`). A backtest still has it there. Name it with its hours before its week or month is over, such as `--syminfo session_corrections=20270102=0930-1600`, beside all days off and short days or beside a market profile that has them. Then it is in the week, as before.
  - `closing_prints` as `true` or `"all"` in the file with a symbol's facts: a backtest passed over it, and it counts as `1` or as `2` now.
  - The grade `excellent`: it asks for every trade now.
  - Programs of your own on the library:
    - In C++, several calls of `strategy_close` without a number of their own; and what a program writes into the copied state between two calculations of `calc_on_order_fills`.
    - With one memory limit for all stores, a list from `set_symbol_calendar`, or a second run that doesn't name the days again.
    - Orders of a program's own beside a script at a price of exactly 0.
    - Live runs by single trades: a requested week, or a requested bar of several days that ends with a Friday, on hours with a night apart from the day that name no days; and a request that the script makes while it runs, where a break cuts a chart bar short.
    - A program that sets `TZ` to another time zone by itself, without `tzset()`.
  - Scripts that are converted again: see [the change log of the converter](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/v2.1.0/CHANGELOG.md).
- **What you have to change yourself:**
  - A live run needs a library that was built with this version: compile the script again and give the run a new `--ledger`.
  - Every other strategy: compile it again, too. A compiled strategy carries its own engine. So one that 2.0.2 compiled goes on calculating as 2.0.2 does, and no program stops it.
  - Closing prints in a live feed, on hours with a break. Say `last` if the feed sends one at each day's last close alone, and `all` if it sends one in front of every break as well, such as noon in Hong Kong, 5:00 in the morning on Taiwan's futures with the night first, or 7:45 for corn. `pineforge-live` asks for the word on a chart of minutes or hours. In a program of your own on the library go from `1` to `2` in the second case. In 2.0.2 `1` was the only setting, and a run waited for a print at each break; now it means one a day, at the last close. A run that still says `1` names the first print in front of a break in the warning `live_input_at_a_close`, and on charts shorter than a day it can give the strategy other bars than its backtest, also where it was right before. If your feed sends only the print at the day's last close, `1` stays right there.
  - Hours that you wrote with the day session first and the night behind it: check the dates in `session_holidays` and `session_corrections`. They are those of the day session now.
  - A market that can trade at 0: say `"trades_at_zero": true` in the file with the symbol's facts, for a backtest and for a live run. A file or a warmup with a price below 0, such as a spread's, needs no such word.

### Price files

- Changed: the run stops at a price file whose `timestamp` isn't in milliseconds. The message names the line, the time, the unit that it looks like and by what you divide or multiply. So it is in `pineforge-run`, `docker/run_json.py` and `scripts/run_strategy.py`, for the chart and for every feed beside it, as CSV or as a binary file. A time behind the year 2099 counts as one in micro- or nanoseconds. A file counts as one in seconds if all of its times lie within seven weeks of 1 January 1970 and its bars stand a thousandth of their timeframe apart, also where a close or a break cuts bars short, as with 240 minutes on a market with a night and a day session. Until now the run took all of them. Binance's spot files have microseconds from January 2025 on: joined with older ones and used as another symbol's prices, such a file showed one price from New Year on. A chart in seconds was played in January 1970. Histories from before 1970 are read as before.
- Changed: the run stops at a price file that writes a day alone, as `20251201`, as it does at `2025-12-01`: a date without a time doesn't say when the bar opened. Until now the number counted as milliseconds in the column `timestamp`, and as seconds in TradingView's `time`, and the run played in 1970 without a word. It stops at a number of eight digits that is neither a date nor a whole minute, too. Write the time at which each bar opens, in milliseconds. So it is in `pineforge-run`, `docker/run_json.py` and `scripts/run_strategy.py`, for the chart and for every feed beside it.
- Changed: `pineforge-live` stops at its start, too, if the times of its history are in another unit than milliseconds, or days alone. The message names the line.
- Changed: the run stops at a price file in which a row has fewer cells than the header has names, or more. The message names the line and both numbers. A download that broke off in its last price had half a number for the last close: 1.16.0 refused such a file, 2.0.0 and 2.0.2 read it without a word. A price with a comma for the thousands, such as `1,234.50`, moved what stands behind it into other columns. So it is now in `pineforge-run`, `docker/run_json.py` and `scripts/run_strategy.py`, for the chart and for every feed beside it; the history of `pineforge-live` names the line, too. As before, the volume may be missing in every row if its name is the last one, and empty cells behind the last name do no harm. If a file has more columns than names, give each of them a name.
- Changed: the run stops at a price file with a quotation mark that is opened and never closed, and the message names the line and the column of the mark. Close it, or take it out. So it is in `pineforge-run`, `docker/run_json.py`, their `csv2bin` and `scripts/run_strategy.py`, for the chart as for every other file of bars. Until now the rest of the file counted as one cell. If nobody read that column, the run ended with fewer bars and said nothing, and if it was a price, the refusal named the last line of the file. `pineforge-live` has always refused such a history and now says where the mark stands. The run stops at a mark that only the next cell's mark closes as well, and names both lines. Until now the rows between the two were missing without a word. A mark in the last cell of a file hides nothing, and such a file is read as before.
- Changed: the `pineforge-selected-admit` helper, which checks price files and counts their rows ahead of a run, stops at a quotation mark that is opened and never closed, or closed only by the next cell's mark, and names the same line and column as the run. Until now it counted the rows behind such a mark as a part of one row.
- Changed: the run stops at a price file with two columns of one name, as two joined tables give them, if the two differ. Give one of them another name, or take it out. The message names the column, both places in the header and the first line in which they do. Until now the last of them counted without a word, and in `scripts/run_strategy.py` the first one, where NumPy read the file. If both say the same in every row, the run goes on. So it is in `pineforge-run`, `docker/run_json.py` and `run_strategy.py`, for the chart, for the feeds beside it and for the columns that a list of feeds names. In TradingView's own file `close` still counts before a line of a script with the name `Close`.
- Changed: the run stops at a chart with a price of 0, and the message names the line. Some price files write a time without a trade as a row of noughts, and until now the run traded at that price. If nothing traded then, leave the row out. If this market really trades at 0, say `"trades_at_zero": true` in the file with the symbol's facts. So it is with the exchange's own days (`own_feeds`). Another symbol's file is read as before, and one sentence, in the report (`/diagnostics/notes`) and on the screen, says how many such rows it has and where the first one stands. A file with a price below 0, such as a spread's, needs no such word. So it is in `pineforge-run` and `docker/run_json.py`, and for the chart in `scripts/run_strategy.py`.
- Changed: the refusal of a chart in which an open or a close lies outside of the high and the low names the line, the time and both numbers, and says what to do. TradingView's own files have a few such rows. So it is in the history of `pineforge-live`, too. In a file beside the chart the run takes these prices as they are, as before, and one sentence for each file says so. A low above its high is refused in every file.
- Fixed: the exchange's own weeks and months of a chart (`own_feeds`) are taken from files that stamp each bar with its first trading day, and its own days from files in which one day opens in the evening and the next one in the morning. Until now such a file was refused, because the run took each bar to last as long as its timeframe, and a week behind a day off then seemed to close behind the opening of the next one. A run never asks when these bars close. A file of another timeframe, such as hours handed in as days, is still refused, and the message says how far apart its bars open. So it is in `pineforge-run` and `docker/run_json.py`. The file of another symbol is checked as before.
- Added: the run says it, once for each file, when it reads a file of the exchange's own bars (`own_feeds`) that 2.0.2 refused (`file_refused_before`, in the report and on the screen of `pineforge-run` and `docker/run_json.py`). 2.0.2 stopped where a bar closes behind the opening of the next one, and without a column `time_close` a bar counts as long as its timeframe, so a week behind a day off was enough. Most of these files are right. But one whose bars are cut or dated by another clock than the market's, or stamped where they end, looks the same, and a request can show one of its bars too early or too late. The warning names the first such bar. Compare a few bars with the chart, and stamp each one at its opening. If they are right, a column `time_close` with the time at which each bar closes ends the warning. No value changes.
- Fixed: a byte order mark in front of the names, as some spreadsheets write it, does no harm in a chart's file and in the history of `pineforge-live`, as it never did in another symbol's file. Until now such a chart was refused with `no column timestamp`. And in TradingView's column `time` a blank may stand in place of the `T`, as in `2024-01-02 09:30:00-05:00`.
- Added: `pineforge-run` and `docker/run_json.py` warn once (`filled_rows_on_days_off`) of a daily file of the chart's own symbol (`own_feeds`, `1D`) that looks as if a program had filled it up with the days on which the market is closed, as `ffill()` in pandas does. On the same two days of the week, in three of four weeks or more, such a file only repeats the bar in front of them. The run goes on and takes these rows for trading days, as 2.0.2 did without a word. So an average of twenty days has them in it, and a request for a day, a week or a month can show one a bar too early or too late. The warning says how many such rows there are and gives the date of the first one. Leave out the rows of days on which the market was closed. An exchange that is open every day writes the same for a day without a trade: say `session`: `"24x7"` for such a market. No value changes.
- Added: `scripts/run_strategy.py` reads the price file that TradingView writes with "Download chart data" as it is, like the container.

### Days, weeks and months

- Changed: a part of the hours over midnight ends on its trading date, wherever it stands in the text. `0845-1345,1500-0500` and `1500-0500,0845-1345` are the same hours now: the night lies on the evening before its day session, and Friday's night opens Monday's day, its week and its month. Up to 2.0.2 the first text had the night behind the day session, so Friday's day and its week ended on Saturday morning. A strategy on such hours gets other days now, over history and live, and can make other trades. TradingView reads the hours in a script's `time()` and `time_close()` part by part, and it names such a night by the date on which it ends, whatever the order. A chart's own hours with the day session first go by the same words here; that is our own reading. Bars of minutes count from the night, too, where the parts lie on one grid: with `0830-1320,1900-0745` those of an hour open at 19:00, 20:00 and so on. The order still counts where a part names its day by `F`, and where a part behind the night opens earlier than the first one, as in `2000-2200,2230-0100,0900-1130`. What was still open on such hours is over with this (#1810): beside a day off a live run could part from its backtest, a backtest could cut the trading day beside it in two, and a daily bar stamped at midnight counted for the trading day before.
- Changed: beside such hours, too, a date in `session_holidays` or `session_corrections` is that of the day session. Thursday, 10 October 2024, off is `20241010`. Up to 2.0.2 it was `20241011`, the date on which the night behind it ended, and a Friday had Monday's date. Check the dates that you give for such hours. The run says so once, in the report and on the screen (`dates_named_by_day_session`), for the chart's symbol and for another one that the script requests.
- Fixed: a day has its closing auction also where one more bar comes a good while behind it, such as 14:30 behind 13:30 on `0900-1330`. Until now that bar counted as trading outside the hours. So requested days, weeks and months, charts of these that the run joins from shorter bars, and `session.islastbar` ended each day with the last bar before the auction, without its volume and without a word. So they did from the day on whose auction came late, such as at 13:33 in bars of one minute or of three. Now a single bar behind the close shows nothing. Two in a row show that trading goes on there, the first of them at the close or behind it and the next one no more than one bar of the file later, and so does an early bar of the next date.
- Changed: a bar that opens exactly where a break inside the trading day begins, such as one of 12:00 on `0930-1200,1300-1600`, is a closing print if trading doesn't go on behind it, as at the close of a day. A requested day, week and month have it now, and so does a chart of these that the run joins from shorter bars; `time("D")` on it is the opening of its day. Until now it was in none of them. Charts and requests within the day stay as they were. A backtest changes only if its file has such a bar and no trading that goes on behind the day's close. Where it goes on there, neither its bars nor the one at the break are in the day, as until now. A single bar behind the close, such as a closing auction at 16:08, doesn't show that: the day has the bar at the break and not that one, and the run says so (`bars_outside_named_hours`); hours with an ending take both in, such as `0930-1200,1300-1600E1300-1611`. None of the files behind the 11,080 comparisons recorded for 2.0.0 has one. A live run has such a print in its day, its week and its month only if you have told it that the feed sends them. So if yours does, set `closing_prints` to 2, or `all`: until then the run lacks a print that its backtest has now, and it warns of the first one (`live_input_at_a_close`).
- Changed: on a day that closes early the bar at that close belongs to every requested bar of minutes that the close cuts short, as at the usual close, and comes with its own chart bar. With a close at 13:00 the `"45"`, the `"60"` and the `"90"` of 12:30 hold it. Until now a backtest gave requests of whole hours, such as `"60"` and `"240"`, that price one chart bar before it came, and those of 45 and 90 minutes never; a live run never had it there. So it was in 2.0.2. Engine 1.16.0 had it as now. The day has to be told by hours of its own (`session_corrections`) or by the list of all trading days, and the day before has to end with such a bar, or the feed has announced them (`closing_prints`). If trading goes on behind the early close, nothing changes.
- Fixed: a closing print behind a holiday whose session the next date has in its hours (`1700F2-1200F1,1700-1600`) is in the bars of 300 minutes, and of other lengths that don't divide a day, as on any other date. Until now it opened a bar of its own, counted from the holiday's evening.
- Changed: with a list of all trading days a requested bar of minutes that the close cuts short holds the closing print, as without the list, in a backtest and live. Until now it ended with the row before, on every day.
- Fixed: on hours joined by `U` a requested bar that ends with its chart bar over a break, such as `"90"` on 45 minutes, comes with that chart bar also where the feed sends a print at the break. Until now a backtest and the history of a live run had it one chart bar late.
- Fixed: where the last bars of a day are missing and its closing print is there, a requested bar that the close cuts short waits for the print, such as `"45"` on a chart of 30 minutes. Until now a request that the script makes while it runs ended one chart bar early, without it.
- Changed: on hours round the clock, such as `1700-1700`, a bar at Friday's close with no other behind it before Sunday's opening is Friday's closing print. It belongs to Friday, to its week and to its month. Until now it began a day of its own, and at the end of a month the next month as well. A chart of single days still gives it a bar of its own. If the data of a backtest end with it, the chart bar that it opens is calculated now, also where shorter bars make the chart. A live run with `closing_prints` set follows its backtest there. Until now the two could differ, and some of these runs stopped. Without the setting a live run still begins a day of its own with that bar, so its requested day, week or month can differ from the backtest's now, and it warns of the first one (`live_input_at_a_close`). If your feed sends such a bar each week, leave it out there and in the history file, and don't set `closing_prints`. Set it to `1` only if you have named no day off of this market and no script on a chart of single days asks for a week.
- Fixed: a backtest on a chart of two or three days whose data end with a Friday calculates its last bar, also on hours such as `1900-0745,0830-1320` (a comma, no day numbers). These hours leave Friday's evening open. Until now the run waited for it, although its bars show that the market trades on Sunday's. So that bar was missing, with its orders and trades, until the file had a later row. Such a backtest, over a range too, has one chart bar more at its end now. Every other end of the data gives what it gave, and so do weeks, months and charts of a day or shorter. A live run has the bar since 2.0.2.
- Fixed: where a chart has no bar on the last day of a week or a month, as while a share is halted, a request for `W`, `2W` or `M` showed it on the bar before already. Example: a chart of hours without Friday showed the week's close on Thursday's last bar; now Monday's first bar does.
- Fixed: beside the exchange's own weeks a request for `W` on a market that trades from Sunday to Thursday lasts as the exchange's week does, from its Sunday to Thursday's last bar, if the hours name the days or the run has the list of all trading days. Until now it could show a week behind one without trading before it was over.
- Fixed: on a market round the clock, such as a coin, a chart that comes in with bars of `2D` or `3D` reads files that are stamped where each bar ends. The exchange's own daily bars (`own_feeds`) tell it by their prices, for the chart and for the exchange's weeks and months beside it, as they do for a chart of weeks or months. Until now a requested week or month came a period late there, or without its last day, and with the chart and the days both stamped at their ends a requested day could come from behind the chart bar.
- Added: a run over history that was told of no day off names the dates on which your bars, shorter than a day, trade and for which the exchange's own daily file (`own_feeds`) has no bar (`days_missing_in_daily_file`, in the report and on the screen). Such a date can be a day off whose trading the exchange counts for its next trading day, or a trading day whose row the file has lost. The run counts it as a trading day. If one of them was a day off, name all days off yourself, that one with them and those of the same year ahead of your first bar. An empty list, `"session_holidays": []`, says that the market has none. Values and trades are unchanged.
- Fixed: the exchange's daily, weekly and monthly files can date each bar by its opening, without a time. Where a day opens on the evening before, that is the date in front of it, and a chart of hours read every bar of such a file as the next day's. That is wrong where a day opens in the morning, and its bar has its own date: from a change of the hours on, behind days off, or on a Monday behind a Saturday that trades. An example: a market has the hours `1900-1850` up to a Friday, and `0800-2350` from the Monday on. A request for `D` showed that Monday's close with Tuesday's last bar, and so it went on for every day behind it; `W` and `M` made of these days were over a day early or late. Now each bar is read as the day that opens on its date. A file that has the dates of its trading days, or a time in each stamp, was right before.
- Fixed: weeks and months beside or made of days that are stamped where the evening opened earlier, as Osaka's days before November 2024 are at 16:30 beside hours from 17:00, count each such day for the evening behind its stamp. Until now it counted with the date that had just closed: a week or a month made of days came with the close of its first day, and one from a file could come with its last price while it still ran. Of 43 markets that we compared, Osaka and Hong Kong change and no others.
- Fixed: on a chart of days, a week or a month from a file ends with its last day also where you have named a date that opens ahead of the usual hours behind a day off, as Hong Kong's 2 October 2026 does on Wednesday at 17:00. Until now the week showed Friday's close on Wednesday's bar already, and so did a month that ends with such a Friday. A month that would begin with a Monday off showed its last close from its second bar on.
- Fixed: a month from a file that begins with a Sunday, and whose first Monday was told hours that open on the Saturday before, such as `1000F2-1800F2,1000F1-1800F1,0700-2200`, begins with that Monday. Until now the month before ended with that Saturday, and the chart showed each month one too late.
- Fixed: a daily file of the chart's own symbol can have a bar without volume for a date on which nobody trades, flat or with the four prices of the bar in front of it, as a table has that is filled up with all days. If you name that date as a day off, or if it is a Saturday or a Sunday that the hours leave out, the run reads the file without this bar now. It had counted it as a trading day, and on the day behind it `close[1]` of a requested `D` with `lookahead` was that day's own closing price, hours before anybody could know it.
- Fixed: a chart from a daily file that stamps each bar at its close is right also if nobody tells the run the chart's timeframe (`PINEFORGE_SCRIPT_TF`, `script_tf`). Until now such a file was read by its openings: `3D` was wrong on nearly every bar, and `W` and `M` on some, without a warning. The run says `days_stamped_at_a_close` there now.
- Fixed: on a chart of days or longer that the run joins from shorter bars, a request for `"D"` beside the exchange's own daily bars shows the day that ends with the chart bar also where the market closes inside one of the shorter bars, such as at 15:35 with bars of an hour from 9:20 on. Until now, in 2.0.2 as well, one session with other hours than the run was told, such as a single Saturday's, could be enough for it to show the day before on nearly every bar.
- Fixed: hours by weekday that open a Monday on the weekend before it, such as `0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2`. That Monday, its week and a month that begins with it opened on the Friday, at the same time of the day, so Friday was over there. They open on the Saturday now, and Friday's day lasts to its own close.
- Fixed: on hours of several entries, such as `0900-1200:3456|1000F2-1300F2,0900-1200:2`, a Monday whose first part lies on its Saturday opens there. Until now it opened on the Friday in front of it, inside Friday's own day, and the bars of the weekend lay outside of all sessions (#1807, #1808, #1810).
- Fixed: on such hours a date counts by what the run was told of it: a Saturday with hours of its own (`session_corrections`), or one on the list of all trading days, is a day, and a date that opens late opens late on a chart of days that the run joins from shorter bars, too. A live run that was told of such a Saturday stopped at its first bar.
- Fixed, also on hours of one entry: where a date's own hours begin on a day off in front of it, such as `1000F3-1200F3,0900-1200` for a Monday behind a Friday off, a chart of days or longer that the run joins opens with these hours. Until now it opened at the usual time of that day off.
- Fixed: on hours with a Monday that already trades on Saturday, such as `0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2`, the bars within the day are counted from each piece of the hours. Until now they went by the time of the day alone: on Monday they began anew at the time at which Saturday had opened, and they ended at the time at which it had closed. So charts and requests of, for example, 120 or 240 minutes had other bars there than the exchange, and a request that was read from the exchange's own file (`strategy_set_native_security_feed`) showed prices that were still to come.
- Fixed: the same holds where the run is told such hours for this one Monday (`strategy_add_syminfo_session_correction`). There the request from the exchange's own file showed prices that were still to come, too, and nothing said so. And `time("D")` on that Saturday gives the opening of these hours; it gave the usual opening time of the day.
- Fixed: on a date with hours of its own, a request that is no multiple of the chart and is read from the exchange's own file, such as `"90"` on a chart of 60, ends its bars by these hours. Where a chart bar ended they were cut by the usual ones, so on a day that opened an hour late a bar that was still running was shown as if it were over.
- Fixed: beside hours that name their weekdays in several entries and have a night in front of each day, such as `1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2`, a Saturday with hours of its own (`session_corrections`) is a trading day by itself, from Friday's evening on, and the evening behind it is Monday's. It is so beside the same hours in one entry, `1500-0500,0845-1345:23456`. Until now `time_tradingday` and `time_close("D")` counted all of it for Monday, and a chart of days that the run joins from shorter bars had both in one bar. Beside the exchange's daily bars a request for a day showed the Saturday's close only on Monday, and one for a week counted the Saturday for the next week.
- Fixed: beside hours whose Monday begins on its weekend, such as `0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2`, a Saturday with hours of its own (`session_corrections`) is a trading day by itself, and Monday opens with its window on Sunday. Until now `time_tradingday` counted the Saturday's bars for Monday, a request for a day never showed the Saturday's close, or beside the exchange's daily bars only on Monday, and a chart of days that the run joins from shorter bars had both in one bar.
- Fixed: on hours that put Monday's night on Friday's evening in an entry of its own, such as `1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2`, a Saturday with hours of its own or on the list of all trading days ends its week and its month. The week ended with the Friday, and beside days and weeks that carry their dates a request showed the Saturday's last price from Friday's last bar on.
- Fixed: on hours that open a Monday on Friday's evening, such as `1800-1730:3456|1800F3-2300F3,0800-1730:2`, a week and a month that end with a Saturday with hours of its own last up to its close, if the run was also told when the Monday behind it opens. They ended with the Friday, and on charts of weeks and months the Saturday lay in the next bar.
- Fixed: where the usual hours write a Monday as one piece over its weekend, such as `1900-1850:3456|1900F3-1850:2`, and `session_corrections` names a Saturday that trades, a daily bar stamped at that Saturday's midnight counts for the Saturday. It counted for the Monday, so a week showed the Saturday's close early.
- Fixed: if you give a symbol's hours by weekday in several entries, such as `1700F-0100,0900-1500:3456|1700F3-0100F2,0900-1500:2`, and the exchange's daily bars beside your chart have one for a Saturday that trades, a chart of minutes or hours now counts that Saturday as a day of its own, as it does for the same hours in one entry. It had Monday's date and close, `time("D")` was `na` on its day session, and `request.security` with the exchange's own weekly bars could show a week's close a day early. On a chart whose own bars are days, `time_close` of the Saturday's bar is the Saturday's close and no longer Monday's. Known: on a chart of days or longer that the engine makes from shorter bars, a requested week still counts that Saturday with Monday. The same hours in one entry are right there, too.
- Fixed: if you give a symbol's hours by weekday in several entries, such as `1700F-0100,0900-1500:3456|1700F3-0100F2,0900-1500:2`, and list all trading days, a Saturday on that list now has its own bar on a chart of days that the engine makes from shorter bars, as it has for the same hours in one entry. If the list opened the Monday behind it without a night, both dates were in one bar: its `time_close` was the Saturday's, and `request.security` with `"D"` showed the Saturday's price on it.
- Fixed: if a symbol's hours change from a date on, such as `0915-1530#20350110/0915-1530`, or come by weekday in several entries without a night, such as `0915-1530:3456|0915-1530:2`, a Saturday or Sunday that trades and that you name nowhere now counts as it does for the same hours in one entry. Its bars counted for the Friday before: `time("D")` was `na` on them, `request.security` with `"D"` left them out, a chart of days that the engine makes from shorter bars had them in Friday's bar, and a requested week could be over before them. If a month began with such a date, `request.security` with `"M"` could leave that whole month out beside the exchange's own monthly bars. A weekday that trades in its evening alone counts as a day of its own on such hours, too; before, a requested week could show that evening's price on the last bar of the day before. A live run with such hours takes the bars of an unnamed Saturday where it stopped before, and says so (`bars_on_unnamed_day`): on the Friday before it a live run and a backtest can differ, unless you name the date in `session_corrections`.
- Fixed: hours in several entries, such as those of an Indian share whose close changes on a date, gave other bars than the same hours in one entry where only the list of all trading days (`symbol_calendar_days`) tells of a special day. A day whose list opens it off the usual grid, as an evening from 18:00 to 19:00, gave its first row to the day before, on a chart of days and in a request, and had no bar itself. A live run stopped there, or showed a month as over with a first Saturday that trades. Both now count the bars from the usual opening, as one entry does.
- Fixed: with hours of several entries, a request for several weeks without a file of its own, such as `"2W"`, showed the close of an evening as that of two whole weeks, where this evening lies behind a Saturday named in `session_corrections` and counts for a day behind the weekend.
- Fixed: where a date was told hours of its own that begin on a day off in front of it (`strategy_add_syminfo_session_correction` with an `F3` or the like), its day, its week and longer bars open at the time that these hours say. They had the usual opening of the day off. With the exchange's own days beside the chart a requested week that begins with such a date didn't come at all, and the script had the values of the week before for one week more.
- Fixed: two dates could share a time, where the hours that you told of a later date begin while the next date still waits for a late opening of its own. A chart of days or weeks could fall apart there, into a bar for each row, and in a live run a bar of hours could end with its first input. That time is the later date's now.
- Fixed: if a date is told hours of its own that open on an earlier day, such as `2000F5-0400F4,0900-1500` for a Monday behind two days off, the week and the month in front of it end ahead of that opening. `time_close("W")` gave the Friday's close, and on a chart of ready weeks or months a request showed that Monday's prices.
- Fixed: a week that opens on a Saturday, because the run was told such hours for its Monday (`strategy_add_syminfo_session_correction`), has its Saturday and its Sunday also where the data begin with them or in the week before. A requested week left them out there, so its open, high, low and volume were those of Monday to Friday, and nothing said so. The same goes for a month that begins with such a Monday. And on a chart of weeks or months a request of the chart's own timeframe has the chart's first bar there; a finished run gave `na`.
- Fixed: on hours that open a Monday on its weekend the last daily bar on file, if it is such a Monday's, lasts up to the Monday's close. A chart of hours that ended with it showed that close on the weekend already.
- Fixed: with hours such as `1900-1850` a month that begins with days off opens on the evening in front of them, and so does the exchange's bar of it. A chart of weeks beside such months showed the old month a week late, if nobody had told the run of the days off.
- Fixed: a chart of weeks or months from ready bars, on hours that open a day on the evening before, no longer shows the next Monday's or the next week's close in a bar that ends with days off that nobody named; and a request in the bar behind such days off goes on up to the end of that bar.
- Fixed: if the first day of a month trades in its evening alone, such as a day off with a session of an hour, and the exchange's own monthly bars lie beside the run, each stamped where it opens, `request.security` with `"M"` missed that month: with lookahead its first bars showed the month before, and without lookahead the month before stayed up to the end of the next one. The same went for a week that begins with such a day and the exchange's weekly bars.
- Fixed: beside the exchange's own monthly bars a request for `M` shows a month whose first trading day is a Saturday, a Sunday or a day that trades in its evening alone. Until now it left that month out and went on with the month before, for five to nine weeks: on charts of weeks that the run joins from shorter bars, if it had the exchange's daily bars as well, and on charts below a week without them.
- Fixed: on a chart of daily bars that are stamped at their openings, beside the exchange's own monthly bars that carry dates, a request for `M` opens a month that begins with a Saturday or a Sunday that trades on that day. Until now the month opened on the Monday behind it: the month before was shown a bar longer, and with `lookahead` still on that Saturday or Sunday.
- Fixed: if a symbol's hours change from a date on, such as `0915-1530#20350110/0915-1540`, and a month begins with a Saturday or Sunday that trades, a `request.security` with `"M"` whose arguments are known only while the script runs showed that Saturday's close already on the last bar of the month before. This happened on charts of months that the engine makes from shorter bars. The month before now ends in front of the Saturday, as it does for hours in one entry.
- Fixed: on a chart whose own bars are days, with the exchange's daily bars beside it, a day that you name as a holiday and that trades all the same (often only in the night in front of it) is now a trading day if both the chart and the exchange's bars have a bar of its own for it. It counted for the next trading date: the week in front of it ended a bar early, `request.security` with `"W"` or `"2W"` could show that week's close before the week was over, and `time("W")` gave the evening as the opening of the next week. A chart that the run joins from minutes or hours was right already.
- Fixed: a range without warm-up bars (`--preroll-bars 0`) whose first whole bar opens on a later date in UTC than the range starts, as behind a start inside the day's last bar or at midnight east of Greenwich. There a request showed days, weeks and months that had begun before the range, with the exchange's own days and weeks also those of the date before. Now it shows what a run over the same bars shows.
- Fixed: a request for another symbol's days, from a file without the column `time_close`, no longer shows such a day before it is over where it holds a day off as well: the night in front of a day off, or short trading that the exchange joins with the next day. The file has one bar for the two, stamped on the evening before. It ended with the hours of the day off, so a script saw its close from one day up to a whole weekend too early. It ends with the last date in front of the file's next bar now. If nobody traded on the day off at all, the bar in front of it comes a day late. With a column `time_close` it comes in time, but not where a day lasts exactly 24 hours, as round the clock.
- Fixed: a request for another symbol's bars within the day, such as `"60"`, from a file without the column `time_close`, ends the last bar of a day with that symbol's hours, and one in front of a break with that part of the day. With the hours `0930-1600` the bar of 15:30 lasted to 16:30, so a chart of days or weeks showed the hour before it, on every bar and without a word. Give the hours in that symbol's `session`; its short days in `session_corrections` count as well.
- Fixed: a request with `lookahead` for another symbol's weeks or months no longer shows a bar before its first trade where the run has the list of all trading days of that symbol (`session_calendar`) and the file stamps its bars at midnight with a Monday or the 1st. If the market was shut on that date, the bar opens with the first day on the list in its week or month, as it does with the day off named in `session_holidays`. Until now it opened as if the market had traded on that date, a day or more too early and mostly without a warning, so a strategy could trade on a price that nobody had yet. A chart of weeks or months that is stamped so and has a list of its own (`symbol_calendar_days`) sees another symbol from that first day's opening on, too. Such a list also says now when that symbol's whole days open, if their file stamps them at midnight and the market opens on the evening before, as on `1700-1600`. Until now each of them, and each week or month that begins with one, showed only from midnight on beside the list, an hour or more late, but from its opening on without it. Bars stamped at their true openings give what they gave.
- Fixed: a request whose timeframe is known only while the script runs, that is no multiple of the chart and is read from the exchange's own file, such as `"90"` on a chart of 60, shows the day's last bar on the last chart bar of the data, too. Where that bar began inside the chart bar, and the data ended with the day, the last chart bar still had the bar before it. The same request with its timeframe in the script's text was right already.
- Fixed: a request whose timeframe the script works out while it runs no longer shows the close of a trading day that has only begun. It did so where the exchange's daily file has a bar for a day off on which the chart has no bar, as where a contract is settled on a holiday. An example with the hours `0900-1700`: a Wednesday is off, and the file has a bar with its settlement price. On Thursday's first bar such a request for `D` showed Thursday's close. The Wednesday's bar keeps its own prices now. A request with a fixed timeframe was right before.
- Fixed: a request of minutes or hours beside the exchange's own file of that length (`strategy_set_native_security_feed`) no longer shows a bar ahead of its close on a date with hours of its own (`session_corrections`), where these count the bars from another time than the usual hours of that weekday (an `A`), such as a Friday's evening told for a Tuesday, or trade on behind their close.
- Fixed: a request of minutes or hours beside the exchange's own file of that length (`strategy_set_native_security_feed`) no longer shows a bar before its end where the file cuts its bars at other times than the run: on a day that opens late, closes late or trades in a break without being named in `session_corrections`, or beside a file cut at whole hours where the market opens at half past. Such a bar shows with the run's own bar in which it ends.
- Fixed: `close[1]` in a request with `lookahead = barmerge.lookahead_on`, the usual way to ask for the last finished bar, had a price from the future there as well: behind a late opening at 8:30 a request of `"60"` showed the price of 9:30 at 9:05.

### The first and the last bar of a day

- Fixed: `session.isfirstbar`, `session.islastbar`, their `_regular` forms, `session.ismarket`, `session.ispremarket` and `session.ispostmarket` go by the trading day that `time("D")` shows, and by its parts. Until now they read the hours by themselves. So a strategy on corn, wheat or soybeans with hours such as `1900-0745,0830-1320:23456` found the market shut in the whole night in front of a Monday, a Saturday that trades had no first and no last bar, and neither had a date that opens late, nor the short day of gold behind a holiday whose session ends in the same hour. 1.16.0 and 2.0.x had it so.
- Fixed: with bars of an hour that the file has as they are and a lunch break told by a comma, such as `0900-1130,1230-1530`, the first bar of the afternoon is the one that holds its opening, at 12:00. Until now the next one, at 13:00, had `session.isfirstbar`. With a `U` in place of the comma the afternoon has none, as on TradingView.
- Changed: the day of `strategy.risk.max_intraday_loss`, `strategy.risk.max_intraday_filled_orders` and `strategy.risk.max_cons_loss_days` begins with each bar that has `session.isfirstbar`, as before. Where that flag stands on another bar now, these limits count from another bar, too.
- Changed: on hours joined by `U` with the day session first and the night behind it, such as `0845-1558U1700-0612`, `session.isfirstbar` stands on the night's first bar, at 17:00, and `session.islastbar` on the last bar of the day session. Until now they stood on the bar of 8:45 and on the last one of the night. With a comma in place of the `U` each part has a first and a last bar of its own, as before.
- Fixed: whether a chart in New York has early and late trading is told by many days of its file and no longer by a single bar. One day in twenty has to show it: with a bar ahead of 9:30, or with one that opens an hour or more behind the close. The run looks at all days before and at least at the first thirty of the file. Until now one bar beside the hours, such as a print at 16:05, took `session.islastbar` from every later day, so a strategy that closes everything there kept its position. And a file whose first late bar came after weeks had its last bar at 16:00 until then. The same holds on every market where `extended_hours` is told and `session_kind` is not. With `session_kind` `extended` the run doesn't ask the bars for it, as before.
- Fixed: where nobody told `extended_hours`, late trading ends where the file shows it: two days that go on behind 20:00 are enough. So in Germany, where it goes on up to 22:00, `session.islastbar` stands on the last bar ahead of 22:00, and `session.ispostmarket` is true up to there. Until now 20:00 local time was the end on every market.
- Fixed: with `session_kind` `extended`, a `session` that holds the whole day, such as `0700-1700`, and no `extended_hours`, the day's last bar is the one with which `session` ends. Until now the run waited for 20:00, and no bar had `session.islastbar`.
- Fixed: a live run waits for the last bar of a day where most of the days before have ended with it: with a print at the close that has a bar of its own, such as in Tokyo, or with a bar behind the hours. So `session.islastbar` stands on the same bar as in its backtest. Until now a live run had it on the bar before that one.
- Changed: late trading ends as much sooner as the regular day does on a short day that is named, as on TradingView: at 17:00 in New York, where `0930-1300` ends at 13:00. Hours of late trading with dates in them (`extended_hours`) say it themselves.

### Values, orders and texts

- Fixed: a script reads `syminfo.mintick` as `minmove` / `pricescale` where the facts of its symbol have these two and no `mintick`, as TradingView's manual has it, and so does a request of another symbol. Until now it read 0.01, and another symbol's was na, without a warning. So a stop at `close - 10 * syminfo.mintick`, `math.round_to_mintick()`, `strategy.default_entry_qty()`, `strategy.openprofit` and the equity of an open position went by the wrong step. Fills, `loss`, `profit` and `slippage` went by the two counts already.
- Fixed: `ta.percentile_nearest_rank` with a missing percentage, such as an `na` that the script works out for some bars, gives the smallest value of its window, as on TradingView. Until now it gave `na` (#1812).
- Fixed: `ta.percentrank` that first runs late on the chart, as in an `if`, has a value at once, as on TradingView. It waits only until the chart has `length` bars, and a bar before the first call counts for none. Until now it was `na` until the first call lay `length` bars back. Only a script that doesn't run it on every bar gets other values (#1812).
- Fixed: `ta.highestbars()` and `ta.lowestbars()` give a plain 0 on a bar that is the highest or the lowest itself, as on TradingView. Until now that was a minus zero: a number above 0 divided by it went to minus infinity, so `close / ta.highestbars(high, 10) > 5` was false where TradingView has true, and `str.format()` wrote `-0` ([pineforge-codegen-oss #867](https://github.com/pineforge-4pass/pineforge-codegen-oss/issues/867)).
- Fixed: below zero, on a chart whose prices can lie between two ticks, a trailing stop sees the bar's high or low also where its trade opens there. If `strategy.entry()` fills at its limit at the high or low and the trail of `strategy.exit()` starts at that very price, the stop goes by the chart's own price, as in Pine, and can lie one tick nearer: the trade then closes right there. Until now it went by the tick alone. Above zero nothing changes.
- Fixed: with `close_entries_rule = "ANY"` a margin call that is found by the same fill as a limit of `strategy.risk` keeps its units of each open trade, as in Pine and as a later call does while the limit holds. This matters beside a trade whose size is below zero, which `strategy.risk.max_position_size` can bring: there the limit's own order leaves trades open, and the call sells on a later day. Until now it was forgotten and only its number counted.
- Fixed: with `close_entries_rule = "ANY"`, while a limit of `strategy.risk` holds, a margin call that finds no unit left because a `strategy.close()` of the script has claimed the whole trade is kept, as in Pine. If the script calls that close again with a smaller size, the call gets what comes free and sells it after the limit. Until now it was forgotten and only its number counted.
- Fixed: beside `trail_price = 0` on a short, the trade shows the comment of the exit's fixed stop (`comment_loss`) where Pine does: when the price has already passed that stop as `strategy.exit()` is called and the next price still reaches it. Until now it showed the trail's. Price, time and size of the trade are as before.
- Fixed: A number under a pattern without a point is no longer rounded to a whole one first where the pattern has an exponent, a per mille sign or a text, as on TradingView. `str.tostring(0.7, "#E0")` is `.7E0` now, not `.1E1`; 0.0678 under `#‰` is `68‰`, not `0‰`; -0.3 under `0 lots` is `-0 lots`, not `0 lots`; and a zero under `#E0` is `E0`, not `0E0`. Only the text changes, no trade.
- Fixed: `str.format_time()` and the dates of `str.format()` write a day before 15 October 1582 by the calendar of that time, in which every fourth year is a leap year, as on TradingView. In a script `timestamp()` counts such a day by the same calendar now, so the text of `timestamp(1200, 5, 17)` is still `1200-05-17`. A script meets these days where a year is missing and counts as 0 (#1812).

### Live runs

- Changed: `pineforge-live` asks which closing prints your feed sends where the hours have a break. `closing_prints=last` is new and means one at the last close of each trading day alone. `closing_prints=all` means one in front of each break inside that day as well, such as noon in Hong Kong or the end of the night in Taiwan. There `1` and `true` no longer say enough: the start names the times at which trading ends and asks for one of the two words. With the wrong answer such a run makes other trades than its backtest. A history with a print in front of a break is refused without `all`; 2.0.2 took it. On hours without a break `1` and `true` stay what they were, and a ledger goes on with `last` in their place. `pineforge-run`, `docker/run_json.py` and a native config know the word, too.
- Changed: a live run on bars of a day or longer isn't asked for that word, because no such bar is a closing print. So one file with the facts of a symbol serves a run on minutes and one on days. A feed of single trades is asked.
- Changed: a chart of days, weeks or months isn't asked for that word either, whatever its feed sends, because none of its bars ends at a break. A print in front of a break in its history doesn't stop it. And no chart is asked about a break behind which the hours go on for a while, as in `0930-1200E0930-1206`: what trades there belongs to the bar in front of it.
- Added: a live run can be told that its feed sends a closing print in front of each break inside the trading day as well, such as 12:00 on `0930-1200,1300-1600` or the end of a night. `closing_prints` is 2 then, or the word `all` in `pineforge-live --syminfo`, in the file with a symbol's facts and in a native config. A chart bar that the break cuts short waits for that print and holds it, and so does a requested bar, as in the backtest. With 1, or `true`, the feed promises a print at the last close of each trading day alone. Until now the prints in front of a break had to stay out of a live feed. If yours sends them and you have set 1, set 2: with 1 the run warns of the first one, and requested bars, and with them trades, can differ from the backtest's. In a C++ program this is `NativeRunSpec::prints_at_breaks`, in C the bit `PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS`.
- Fixed: a live run with `closing_prints` set to 1 calculates a chart bar that a break inside the trading day cuts short, such as the hour from 11:30 on `0930-1200,1300-1600`, with the last input in front of the break. Until now it waited there for a print that such a feed doesn't send, so the script saw the bar only with the first input behind the break, and its orders came late. If a print comes there all the same, it is in no chart bar, and `pineforge-live` names the first one.
- Fixed: `pineforge-live` no longer trades at a price at or below 0 that only says that nothing traded. Some feeds write a quiet minute as a bar of zeros, as a trade at 0, or with -1. 2.0.0 and 2.0.2 took these for prices: a stop filled at 0, and that order went out to the webhook. 1.16.0 ended at the first one. Now such a bar or trade is time without a trade, like a `time` event: no order fills, the position stays as it is, and the run goes on. The same rows of the warmup are read in the same way. The warning `price_of_zero` on the screen names the first one, and at the end their number. A ledger in which one of these versions took such a price can't go on; the refusal names the input, and you begin a new ledger. The [runner guide](runner/README.md#a-price-of-0) has the details. A program of your own that sits straight on the library gets every price as it comes, as before: where nothing traded, leave the bar or the trade out and call `strategy_stream_advance_time` instead.
- Added: `trades_at_zero`, in the file with a symbol's facts or as `--syminfo trades_at_zero=true`, tells `pineforge-live` that a market can trade at 0 or below, such as a spread: then every price counts. A warmup with a price below 0 says the same, and the run names it at its start in the warning `prices_below_zero`; `false` takes that back. A price in the feed never decides it.
- Fixed: in a live run by single trades an exit is booked at its own limit when another order at the same price has just traded and a single trade jumps over both. A lot of 8 units has its take-profit at 44, and a plain order sells 2 units at 44, too. A trade jumps from 42 to 47: all 8 units go at 44. Until now, in 2.0.2 as well, the order was booked at 44 and the exit at 47. Backtests are unchanged.
- Fixed: in a live run whose feed sends markers (`strategy_stream_push_calculation`), a limit that has waited for a new bar is booked at its own price from the bar's first marker on, as TradingView books it. A buy limit stands at 44, the bar opens at 46, the next trade is 42, and then comes the first marker: it buys at 44. Until now, in 2.0.2 as well, it bought at 42. A script that declares `calc_on_every_tick` had the same at the end of each bar in a program that sends no markers. If the bar opens beyond the limit, it still pays the open. Backtests are unchanged. The state hash of a live run that meets one of these two cases (`strategy_stream_state_hash`) is another one than with 2.0.2.
- Fixed: in such a run the orders are no longer led back to a bar's opening where no trade has gone back to it, as on TradingView. A stop-limit buys from 43 on and pays 44 at most. A bar opens at 40 and trades at 47, and then comes the first marker: the order waits until a trade is at 44 or below. Until now, in 2.0.2 as well, it bought at 44 in the same moment. In the same way a lot that had opened at 47 could be stopped at the opening at once; it is held now until the price is really there. Backtests are unchanged. The state hash of a live run that meets this case is another one than with 2.0.2, too.
- Fixed: `pineforge-live` trades a chart of several days, such as `2D`, `3D` or `5D`, as a backtest does when its bars come from shorter ones (`--input-tf 1D` or `--input-tf 30`). Such a chart counts the dates that trade. In 2.0.0 and 2.0.2 the runner counted every date from 1 January, weekends too, so on a market that rests on some days its chart bars held other days than the backtest's and a strategy traded otherwise. Charts of one day, of weeks and of months were right, and so was every chart of a market that trades round the clock on all days. Now the strategy joins the shorter bars itself. A chart bar that ends with a Friday comes with Friday's last bar, also where the hours name no days, and one that opened before the first bar of the warmup is left out, as in a backtest. A ledger of 2.0.0 or 2.0.2 doesn't go on with this version, on any chart.
- Fixed: with a feed of bars finer than the chart's (`--input-tf`), `pineforge-live` gives a strategy the chart bars, the requests and the trades of its backtest over the same bars, on every chart. The strategy now gets the finer bars themselves and joins them. Until now the runner made the chart's bars itself. So a request that isn't a multiple of the chart's timeframe, such as an hour on a chart of 45 minutes or a month on one of weeks, was made from whole chart bars. So was a requested day, week or month of a share with early and late trading, whose regular hours begin or end inside a chart bar: its open, volume and at times its close differed. And without the weekdays in the hours a week's bar came only with the next week's first row; now it comes with Friday's last one. The report of such a run counts every finer bar (`input_bars_processed`) and values an open position at each.
- Fixed: a live run takes the daily, weekly and monthly bars that a backtest takes, wherever the feed stamps them: at midnight, by the exchange's clock or by UTC, at the opening of the day session behind a night, or at the close. `pineforge-live` had refused all but those at the opening, and a program of your own on the library stopped with the first bar behind a change of the clocks if its bars were stamped at midnight by the exchange's clock. Where midnight by UTC lies in the evening of the day before, as in winter with hours such as `0400-2000` in New York's time zone, requests of `2D` and `3D` ran a day ahead of the backtest; they show the same bars now. A bar that doesn't fit the others of its feed, such as one stamped at 9:31 behind bars of 9:30, is still refused.
- Fixed: in a live run made from the exchange's daily bars, on hours with a night apart from the day, such as `1900-0745,0830-1320` for corn, wheat and soybeans, a bar of several days (`"2D"`, `"3D"`, `"5D"`) that begins on a Monday opens on Sunday's evening, as in a backtest, if the daily bars are stamped there. It is so on the chart and in a request. Until now it had the time of Friday's evening from the first new Monday on, so a script that reads the time or the weekday could trade otherwise. Prices and sizes were right.
- Fixed: a live run on bars of minutes no longer stops at the first bar behind a weekend if the hours name their days and have a night apart from the day, such as `1900-0745,0830-1320:23456` or `1900-0745U0830-1320:23456`, and the market trades Monday's night on Sunday's evening. It has the bars, the requested values and the trades of a finished run. Until now it stopped there, in 1.16.0 as well, which took such hours with the comma alone. A bar that is missing in that night stops the run, as on any other evening; until now a run that began inside the night or got over the weekend with `stream_advance_time` didn't see that. A live run on single trades went on there, but with the `U`, on charts of 30 minutes to four hours, a requested day had a price from an unfinished one up to Tuesday's close: that of the first chart bar of the night for Monday's close. That is cured, too.
- Fixed: `pineforge-live` goes on behind such a weekend as well, on bars of the chart and on finer ones (`--input-tf`). The strategy gets each chart bar of that night with its last finer bar, and a missing bar is refused in the words of every other evening.
- Fixed: in a live run beside a list of all trading days (`symbol_calendar_days`) a request in the chart's own timeframe has the closing print where the chart's last bar holds it, such as `"45"` on a chart of 45 minutes or `"240"` on one of 240 for `0930-1600`. Until now it ended with the row in front of the close, on every day and from the history of the live run on, so a script that trades by it could trade otherwise than its backtest. Such a feed can send its prints now, with `closing_prints` set.
- Fixed for live runs that join the chart's bars from shorter ones, on hours joined by `U`, such as `0930-1200U1300-1600`: where the feed sends a print at the break, a request of the chart's own length comes with its chart bar in the history of the live run, too. It came one chart bar late there, so the strategy could trade otherwise than its backtest. And with `closing_prints` set a chart bar that opens inside the break and goes on behind it, such as that of 12:00 on a chart of 90 minutes with the hours `0930-1200A0900U1300-1600`, holds all of its rows. A program of your own on the library got it with the first one alone. No backtest changes.
- Changed: a live run that joins a chart of weeks or months from shorter bars takes a bar of a Saturday or a Sunday also behind the week's last weekday, where the hours name no days. Such a bar is in no bar of the chart, and the warning `bars_in_no_chart_bar` names the first one. Requests read it. Name such a date with its hours in `session_corrections` before its week or month is over, beside all days off and short days or beside a market profile that has them: then the week ends with it, as in a backtest. Until now a program of your own on the library stopped there, and `pineforge-live` kept every such week open until the next one began.
- Fixed for the live runs of a script on hours that go on for a while behind their close, such as `0845-1345E0845-1346` or `1300-1600E1300-1611`: a bar that opens there, such as that of the last minute or of a closing auction, goes into the last bar in front of the close, as over history, in the library and in `pineforge-live`. Until now `pineforge-live` stopped at such a bar, in the history file as well. So did the library on a chart of longer bars than the feed's, and on one of the feed's own bars it made one more chart bar. Once such a bar has come, in the history or live, the last bar in front of each such close waits until those hours are over: for a bar that ends with them, a time told at their end or later, the next bar or the end of the stream. If your feed has none on some day and tells no time, that day's last bar comes with the first bar of the next session: tell the time if you need it earlier. If the first one comes live, its chart bar has been calculated by then. The warning `bars_in_no_chart_bar` names it with its price (`first_close`), and from the next day on the run waits. Where none has come, nothing waits, also with `closing_prints` set. No backtest changes.
- Fixed: on such hours a live run on a chart of longer bars than the feed's goes on if the feed tells the time while they go on, such as 13:45:30 on `0845-1345E0845-1346`. Until now it stopped there (`native time advance regresses the decision floor`).
- Fixed: `pineforge-live` takes closing prints on a chart of weeks or months that it joins from shorter bars. Until now it ended such a bar with the first day's print and refused the history at the start, with `bar[1].timestamp must be strictly increasing`. A week or a month now goes on behind each of its days and comes with the print of its last one, as in the backtest.
- Fixed: in a live run on hours that join a night to the day behind it with a `U` and name their days, such as `1500-0500U0845-1345:23456`, a requested bar within the day that reaches into the break behind Friday's night, such as one of `"45"`, `"90"` or `"240"`, comes with the last bar of that night. It came with Monday's first bar, and a strategy that reads it could trade one bar later than in its backtest.
- Fixed: a live run on bars of weeks or months that is told the list of all trading days alone (`symbol_calendar_days`) goes on where a week or a month opens with trading on a day off, such as a Friday off with a session that counts for Monday, and behind a week that is off as a whole although one of its dates trades. Until now it stopped there, and the days off had to stand in `session_holidays` as well. A bar that is really missing still stops the run.
- Fixed: in a live run that has announced its closing prints, on days that close off the grid of the chart's own bars, such as at 15:30 with bars of an hour from 9:15 on, a requested bar that the close cuts short comes with the print, as in a backtest. Until now it came one chart bar earlier, without it.
- Fixed: in a live run on rows shorter than the chart's bars, on hours with a night apart from the day, such as `1900-0745,0830-1320`, a request shows its last bar at an early close with the print, as in a backtest. Until now it came with the next day's first bar.
- Fixed: in a live run on a short day that is listed, the last chart bar comes at the listed close. Until now it came with the next day's first row. It is so whether `session_corrections` or the list of all trading days (`symbol_calendar_days`) names the close. If the feed goes on behind it, what still comes for that bar is in no chart bar, and the run names the first of it (`bars_in_no_chart_bar`).
- Fixed: in a live run that has announced its closing prints, on a date that closes later than usual or trades in the evening alone, a requested bar that this close cuts short comes with the print, as in a backtest.
- Fixed: with a list of all trading days and `closing_prints` 2 (`all`), a live run no longer ends a requested bar of minutes in front of a break before its print has come, such as `"45"` at 5:00 in Taiwan.
- Fixed: in a live run, on a holiday whose short session the next date has in its hours (`1700F2-1200F1,1700-1600`) and that `session_holidays` doesn't name, a request in the chart's own timeframe or a longer one shows its whole bars, as in a backtest. Until now it showed each bar with its first row alone, without a word.
- Fixed: in a live run beside a list of all trading days (`symbol_calendar_days`) and hours that change at a date, a requested month no longer ends with the Saturday that opens it. Until now the request showed that one day as the last whole month up to the month's end.
- Fixed: in a live run on days that are stamped inside the session that the run was told, such as gold at 18:00 beside `1700-1700`, a chart bar or a requested bar of several days opens with the stamp of its first row, as in the backtest, also behind a day off of `session_holidays`. Until now it opened where the hours do.
- Fixed: a live run on a chart of several days made from daily bars shows what the finished run shows on a date that was told hours of its own which begin on a day off in front of it. A chart bar that begins with it had the usual opening of the day off for its time, and a request that ends with it (`2D`, `3D`) showed its new value only one chart bar later.
- Fixed: a live run on bars within the day, on a date that was told other breaks than the usual ones, such as `0930-1130,1330-1700` beside `0900-1200,1300-1700`: a request for more minutes than the chart has could show its new value one bar late in front of the break.
- Fixed: a live run on a chart of several days, such as `3D`, no longer stops with "native script interval lookup failed" behind a day off on which somebody has traded, where the next date has hours of its own by day (`session_corrections`). The bars between the two, such as those of a Sunday's evening, belong to the bar that the trading on the day off has opened, as in a backtest.
- Fixed: in a live run whose hours name the days ahead of a date, as `0900F2-1900F2,0900F1-1900F1,0800-2350` does for a Monday with its weekend, the chart bar in front of a Monday off ends with its own last row. Until now it waited for that Monday's weekend, and its order went out a trading day late. And a part of such hours that ends with a print of its own (`closing_prints`) keeps that print, in a live run and in a backtest. Until now the print opened a day of its own, and on it `time("D")` showed an opening at which nobody had traded.
- Fixed: in a live run, on a day that the list of all trading days (`symbol_calendar_days`) closes later than the usual hours, or that trades in the evening alone, the chart's bar at the usual close goes on with what trades behind it. It was calculated too early, with a part of its bars, and sent its order. By finished bars the run then stopped, and by single trades the rest of the day was missing in the chart's bars.
- Fixed: in a live run, on a Saturday or another date that the usual hours leave out and the list of all trading days (`symbol_calendar_days`) names, the chart's bar ends at the close that the list gives this date. It ended where the hours close on other days, so with an early close its order went out only with the next bar of the feed.
- Fixed: a live run calculates the last chart bar of a Saturday or a Sunday that only the list of all trading days has (`symbol_calendar_days`) at the close that the list gives it, also behind the usual close or in an evening alone. It came with the next trading day before.
- Fixed: on a live run of daily bars a request for two days (`2D`) came one bar late where the next date has hours of its own that open behind the usual ones, as with `session_corrections` `[20241101, "1800-1900"]`. Now it is over with the day in front, as in a backtest.
- Fixed: in a live run beside a list of all trading days (`symbol_calendar_days`), a request in the chart's own timeframe, such as `1D` on a chart of days, has the time and the rows of the chart's bar, as in a finished run. Where the list opened the day later than the usual hours, it had the list's opening for its time.
- Fixed: in a live run on hours with a break and bars longer than what trades in front of it, such as 480 minutes on `0930-1200,1300-1600`, a requested day, several days or a week no longer counts as over with the last bar before the break. It was shown there without its afternoon.
- Fixed: in a live run by single trades, on hours with a comma or in several entries (`0915-1130,1230-1530`) and a day that only the list of all trading days (`symbol_calendar_days`) closes later than usual, what trades behind the usual close belongs to the row and to the chart's bar it falls into, as in a finished run. It was in no bar.
- Fixed: a live run that begins right behind a close, or behind a break in the day such as noon, knows that the last bar of each request is over that this end cut short. Until now a request for a timeframe below a day with `lookahead` that reads the bar before (`close[1]`) was one bar too old from the start on, until the first of its live bars was over, so a script could trade otherwise than its backtest. This concerns programs of your own on the library, for `pineforge-live` refuses such scripts at their start. A live run that begins inside a day, and every backtest, give what they gave.
- Fixed: in a live run whose feed has announced its closing prints, a request with `lookahead` that the script makes while it runs reads the right bar at such a print, too. The bar that a close cuts short takes the print. Until now it counted as over with the row before and came once more with the print, so a script that reads the bar before (`close[1]`) got the newest one in its place there, one bar too new, also in the history of the live run. Requests that stand in the script's text were right, and so is every backtest. One case is left: on a day that closes early, such a request for `D`, on a Friday also for `W`, still shows that day's own close at the print (#1810). Write its timeframe as a fixed text there. This concerns programs of your own on the library as well.
- Fixed: with more than about 3,000 positions open at once, `pineforge-live report` reads the ledger of a live run, and the run starts again without its saved state. Until now both ended with `JSON frame exceeds 1 MiB`, because the ledger's row of an input names every open position, about 340 bytes for each, and the program took none of more than 1 MiB. Only the report from before the first input came, checkpoints were left out, and a run whose file `<ledger>.state` was gone, damaged or out of date did not start any more. The run itself went on, and its ledger has everything: this version reads it.
- Fixed: a day off or an early close that you add to the days of `pineforge-live` because it has stopped the run no longer costs the ledger where it lies right behind the last recorded bar. What that bar had left open ends with it now, such as a requested day, or a chart bar that the early close cuts short. The start records the bar anew, with the `time` events behind it, and says so on the screen. Until now it was refused with `native replay state/action count mismatch` where a requested bar ended there. It still is if that bar has brought an order.
- Fixed: a live run takes a warmup of more than about four million bars. Until now it ended before the first live bar with `native ledger database operation failed`, because the ledger kept the report of the warmup as one value, and SQLite takes 1,000,000,000 bytes for one. Each bar has about 90 bytes in that report and each closed trade about 800, so a strategy that trades often came to the limit with fewer bars. A longer report now lies in the ledger in parts of 1 MiB, and so does each checkpoint of it, in the table `report_parts`. A ledger without such a report stays as it was. An older version refuses one that has it.
- Fixed: the file of a live run's warmup can have any size. Until now one of more than 512 MiB, about nine million bars, was refused with `artifact exceeds size limit`, and no page said so. The engine takes up to 2,147,483,646 bars.
- Added: a live run goes on with its ledger when its market profile has changed and its strategy library hasn't. It keeps the facts that it began with, and takes from the profile of today the days off and the short days from the day of its last recorded bar on. The start names those that are new, and every start names what the profile has otherwise now. A new ledger takes the profile as it is.
- Added: a refusal of `pineforge-live` because the ledger belongs to another deployment names the facts of the symbol that this start has otherwise, with both values, such as `mintick 0.01 -> 0.25`. The ledger has to be one that ran with `--market-profile` or with a `--syminfo` file.
- Added: a live run that comes to the end of its market profile's days off says so then.
- Added: a new ledger of `pineforge-live` notes what it belongs to, part by part: the strategy's library, the warmup file, the facts of the symbol, the listed days, the settings and the webhook routing, each with a sum of its own. `sqlite3 orders.sqlite3 'SELECT identity_parts FROM metadata'` shows them, and two ledgers beside each other show which part is another one. What a start refuses is the same as before. A ledger from before has no such note.
- Changed: when a ledger refuses a start because the script, the history or an option is another one, `pineforge-live` names the parts that differ, such as `settings` or `warmup`. A ledger that 2.0.2 or an earlier version began has noted none, and there the words stay as they were.
- Changed: `pineforge-live` says what to do when the strategy's library was built with another version of PineForge: compile the script again and give the run a new `--ledger`. Until now the start ended with `strategy engine layout mismatch` and two numbers, and nothing else. `pineforge-run` and `docker/run_json.py` say it in the same words where they refuse a library.
- Added: a live run says at its start where it can part from a backtest over the same bars (`live_run_can_part`), with what to do. One case is `hours_go_on_unseen`: the hours go on behind a close, such as `0845-1345E0845-1346`, and the history has no bar there.
- Added: a live run on a chart of several days, weeks or months made of bars of days says at its start if one of its bars can come a trading day late: the case `several_days_wait_for_the_next_row` in the warning `live_run_can_part`. It is the bar that ends with the first day behind a day off, where a night lies apart from the day, as in `1500-0500,0845-1345`, and the feed stamps that day with the evening of the last day that traded. The trades are those of a backtest. A time told behind each bar of the feed, a few minutes after the close of its day and ahead of its evening, gives the chart bar in time.
- Added: another case of that warning is `day_off_ends_unseen`. The list of all trading days counts the trading of a day off for a later date and doesn't say when it stops. There a live chart bar can only end with the next bar of the feed. Hours of the later day's own (`session_corrections`) tell the end, and then nothing is said.
- Added: a live run names the first bar or trade that comes on a day off of `session_holidays` (`bars_on_named_day_off`). Until then it took that date for closed, so its `time_close()` of several days, a week or a month that ends in front of it was a later one than in a backtest. The list of all trading days (`symbol_calendar_days`) tells a live run ahead that such a date trades.
- Changed: a live run says `bars_on_unnamed_day` with the first bar or trade of a day that the hours leave out, such as a Saturday, if the script asks for a day or longer. It learns of the day only then, so a week, a month or a bar of several days can have ended without it. Name the next one with its hours before it comes; the warning has the line, such as `session_corrections=20350120=0915-1530`. Values and trades are unchanged.
- Fixed: a live run says it (`bars_in_no_chart_bar`) where `session_corrections` gives two dates the same hours, such as a Friday from 08:00 to 18:00 and the Monday behind it from that Friday's 07:00 on, and so a bar of the later date, on a chart of days or weeks, opens ahead of one that the script has had. The script doesn't get that bar, while a backtest shows it. Until now nothing told of it. Give each hour to one date.
- Added: the ledger of a live run keeps what the run has warned of, and `pineforge-live status --ledger L` shows it as `warnings`, each warning once with its newest counts. Until now a live run had its warnings on the screen alone.
- Added: the warning `closing_print_missing`, once in a live run and on the screen of `pineforge-live`. It names the first close at which a print that the feed has announced with `closing_prints` didn't come, by its day and time, and says what follows and what to do. Until now nothing told that such a run waited, and the strategy could make other trades than its backtest. A run gives it with the next bar or trade, or with a time behind the close. While a live feed is silent, `pineforge-live` also says that a print hasn't come yet, two minutes behind the time at which it is due and with the minutes that have passed. A closing auction can take ten minutes and more; if the feed sends none, you can still hand one in: one more bar, stamped at the close, with the last price and volume 0. Neither changes a value or stops the run.
- Changed: the refusal of a second bar with the time of the last one says so, with its day, its time and the time zone, in the library and in `pineforge-live`. At a close it adds that a run takes one bar there, your own or the feed's. Until now the words were `native duplicate overlapping input slot`, or that the market is closed at that time.
- Changed: a live run that gets its warmup through a pipe doesn't read on behind a line that it refuses. Until now it read to the end of the pipe first and then said what is wrong. Beside a memory limit this holds for the first line, which names the columns.
- Changed: where `pineforge-live` refuses a bar ahead of the hours of its date or behind them, it says how to run a chart with early and late bars: all of its hours in `--session`, the regular ones in `--syminfo regular_hours`, and `--syminfo session_kind=extended`. For a share in New York the market profile `us-shares-extended` has them. Where you chose a market profile the refusal stays as it was. Until now it said only that the market is closed at that time.
- Changed: two messages say what to do about a bar that comes some minutes behind a close, such as that of a closing auction in Hong Kong. On a chart of days, weeks or months joined from shorter bars the hint of `bars_outside_named_hours` names the way to count it: write the hours with an ending that holds it, such as `1300-1600E1300-1611`. A program on the library's native interface takes no bar of its own there, as before, and its refusal now gives the day, the time and the time zone of that bar and says to leave it out or to join it to the last bar in front of the close. Until now the words were that its timestamp is `not a canonical slot label`. `docs/pages/mtf.md` says how to write such hours.
- Changed: where a live run refuses a bar as "out of order or off the input grid", it says which bar it means, where the feed's bars open there, and what to do with a closing print that doesn't fit the feed's bars.
- Changed: where the history of a `pineforge-live` run doesn't fit its hours, the refusal ("native warmup bar is not aligned to the configured calendar") names the first such bar and when the bars around it open by the run's hours. If every bar of the history fits hours that count from the full hour, as TradingView's bars of an hour do for a share in Hong Kong, the refusal has the hours to write, such as `0930-1200A0900U1300-1600` for `0930-1200,1300-1600`. A live bar beside the hours is named in the same way, and so is one that comes behind a time that the run was told.
- Changed: for a closing print that lies within the feed's last bar, such as one at 16:00 beside bars of an hour that count from 9:30, `pineforge-live` says to leave the print out or to hand in shorter bars. It named the setting `closing_prints`, and with it the run stopped at the next such print.
- Changed: a live run that refuses a bar at the usual close of a day says first how to give that date its own hours, as `session_corrections=20350214=0930-<close>` or as a row of the native configuration, and names `closing_prints` behind it. A day that trades longer than its hours needs the first; the setting is for a feed that sends the price of the closing auction as a row of its own. No order and no bar moves.

### What a run says

- Added: hours that are cut at midnight, such as `0000-0500,0845-1345,1500-0000`, give the run other days than the exchange has. It says so first on the screen (`session_cut_at_midnight`), at a live start and ahead of the report's figures (`read_first`), with the line to write.
- Added: the warning `days_cut_elsewhere` also comes for two more kinds of files, and its hint says how the file was put together and what helps. One has months that carry dates without times, each dated by its last day or by the evening on which it opens. The other has weeks or months that somebody has made of exported days, as pandas does from one Monday's midnight to the next: where a day opens on the evening before its date, such a week holds Tuesday to the next Monday. No value changes.
- Added: the run says so when the dates of a file of weeks or months aren't the first days of its bars. Many files date a week by its Friday or, as pandas' `resample("W")` does, by the Sunday behind it, and a month by its last day. The engine reads each date as the first day of the bar, so a request for `W` or `M` shows such a bar about a week or a month late. Where the prices of the chart's bars show this, or where most of the dates are no first days, the report has a warning now (`bars_carry_dates_alone`). It names the first such bar and says what to do: date each bar by its first day. No value changes.
- Added: the warning `chart_bars_stamped_ahead` also comes where a chart of weeks or months carries dates without times and each is the last day of its bar, such as a Sunday. The run takes such a bar for the week or the month behind it, so a request beside the exchange's own bars can show prices of that one. On hours with a night it doesn't come for every chart of weeks. Date each bar by its first day. No value changes.
- Added: the warning `days_stamped_at_a_close` also comes where the run joins its chart from bars of several days that are stamped at their ends, such as `4D` from bars of `2D`, also on a market that trades round the clock. A requested week or month can come a bar too early there. Stamp these bars at their openings: then all of it is right. No value changes.
- Added: the warning `whole_session_on_day_off` also comes once where `session_holidays` names a date that has a bar of its own on a ready chart of days, and the script asks for several days: by a request, by `time()` or by its chart. The count of days leaves that bar out. If the exchange counts it, each bar of `2D` or `3D` is off by one day from there to the end of the year. Give the date its hours in `session_corrections` then, or take it off `session_holidays` if it had the usual ones. No value changes.
- Added: a run on a chart that comes in with bars of several days each, such as `2D` or `3D`, asks once for the market's days off if nobody has named them and the script requests a day or longer (`days_off_not_named`, in the report and on the screen). The bars don't show a day off, and one that nobody has named shifts the run's count of days up to the end of its year. So a requested day, week or month can come a bar late or too early on many of them. With all days off in `session_holidays`, or with a market profile that has them, the values are right. For the types `forex` and `cfd`, where each date of the hours counts, it speaks only if the bars themselves pass over one. The values themselves are those of 2.0.2, whose programs stopped on many of these charts with a message on the files beside them.
- Added: the run says it when it can have more days than the exchange (`holidays_counted_as_days`, in the report and on the screen). Many markets whose day opens on the evening before, such as `1700-1600`, also trade on holidays, and the exchange counts these bars for its next trading day. The bars don't show that, so a chart of days that the run joins from shorter bars, a requested day and several days have a day too many there. The warning names the first date that stops at least an hour ahead of its close, as such a holiday or an early close does. Name every holiday of the exchange in `session_holidays`, also those that traded for their whole hours, and each early close with its hours in `session_corrections`. Values and trades are unchanged.
- Added: the run says it when no bar came by day on a date that the hours name, nobody has said that it was a day off, and something that the script asks for can be wrong for want of it (`untold_days_without_bars`, in the report and on the screen). The commonest is New Year's Day: with data from 2 January on, a request for `M` stays `na` to the end of February, one for `12M` to the end of the next year, and `2D` puts other days together all year. The warning also comes where such a request shows a January that lacks its first trading day, where the evening in front of a day off has trades, for `time("W")` and `time("M")` that count from a day off, and in a live run, which can't know a day off before it comes. It names the first such date, how many there are, what hangs on them and what to do: mostly to name all days off in `session_holidays` and the early closes in `session_corrections`. On `forex` and `cfd`, where each date counts, it only asks for data from some days earlier. Values and trades are unchanged.
- Fixed: the warnings `holidays_counted_as_days` and `untold_days_without_bars` also come on hours of several entries of which only some have a break behind the night, such as `1700-1600:3456|1700F3-2300F3,0900-1600:2`. Until now one such entry was enough to silence them for all dates, and a requested week or month could show a price from behind a holiday without a word.
- Added: the run says it when the list of all trading days (`symbol_calendar_days`) ends ahead of the last bar (`listed_days_end_early`, in the report and on the screen). Behind it the usual hours count: a day off is a trading day there, and a day that closed early lasts to its usual close, so a day, a week or a month can come out wrong. Hand in the list to the end of the data, and for a live run with the days that are still to come. Values and trades are unchanged.
- Added: the run says it when the list of all trading days (`symbol_calendar_days`) leaves out a day on which the bars trade (`bars_on_unlisted_day`, in the report and on the screen). Such a day counts as a day off, so a requested day, week or month can come out wrong, also with a price that is still to come. Until now nothing told of it. If the market was open that day, put it on the list. If the exchange counts these prices for its next trading day, name the date in `session_corrections` as a day off, such as `20350115=DAYOFF`. If the market was shut, take these rows out of the file.
- Changed: the warning `listed_days_begin_late` also comes where the list of all trading days (`symbol_calendar_days`) begins inside the first bar of a chart from a file of weeks or months, as far as shorter bars beside the file, such as the exchange's days, or the file's own stamps show it, and with days off ahead of the list named in `session_holidays`. `pineforge-run` and `docker/run_json.py` write it to the screen, too. Its `hint` says what can come out wrong and where the list has to begin. It can also come for a list that begins exactly with the data, beside a file that is cut at another place's midnight, or one of weeks or months that dates its bars by the calendar; it never comes for one that begins a year before them.
- Changed: the warning `weekday_without_bars_counted` gives a way out that ends right when you follow it to the letter. It asks for all days off in `session_holidays`, also those of the same year ahead of your first bar, and not only for the first one, with which the warning was gone and the others still counted; and for each early close in `session_corrections`. It also names a market profile that has the days, and so do `bars_on_unlisted_day`, `no_bars_outside_regular_hours`, `untold_days_without_bars` and `days_without_last_bar`. Values and trades are unchanged.
- Changed: no hint asks for a single day off in `session_holidays` any more. Beside a market profile such a list of your own takes the place of all its days off, and without one every other weekday counts as a trading day as soon as one date is named. The refusal of a missing bar in a live run and the warnings `bars_on_unlisted_day` and `bars_on_unnamed_day` name the date for `session_corrections`, a day off as `20270720=DAYOFF`: these entries are joined with the profile's.
- Changed: each hint that asks for days off also asks for those of the same year ahead of your first bar, such as 1 January. The first week, the first month and a count of several days begin with them, and no bar shows them.
- Fixed: `bars_on_unnamed_day` no longer comes for a Monday that the hours name. It came on hours with a night apart from the day that name their days, such as `1900-0745,0830-1320:23456`, if the market trades Monday's night on Sunday's evening. Values and trades are unchanged.
- Added: the warning `days_without_last_bar`, once, in the report and on the screen. It comes when the script reads `session.islastbar` and a day has no bar with it because its bars stop ahead of its end, and nobody has named the day. What the script closes there stays open over such a day. It names the first of them, and how many there are in a backtest. If the exchange closed early, name the day with its hours in `session_corrections`, or take a market profile.
- Changed: `bars_outside_named_hours` also comes for a day that the hours leave out, if its bars show that it trades and some lie beside its hours. It no longer comes for bars inside the hours that a list of all trading days gives its date.
- Changed: a script whose price step nobody named says what that does to it. It counts in steps of 0.01 then, as TradingView never does, where the step is the market's own: with `loss=50` a future in whole points has its stop half a point away and not fifty. The run says it once (`price_step_not_given`), in the script's own numbers, when the script gives a distance in steps (`loss=`, `profit=`, `trail_points=`, `trail_offset=` or `slippage`), or when the prices of the last 250 chart bars don't fit 0.01: more than a third of them lie between two steps, or all are multiples of a coarser step such as 0.25 or 1. It names the step that the prices show, for you to compare with your market's. Until now a coarser step was never mentioned, one price between two steps in the first 1,000 bars was enough for a line, and the step in it was read off that one price. Name the step, also if it is 0.01, and the line goes away.
- Added: the run says so, too, when the step that you named is too coarse for the prices (`price_step_too_coarse`): more than two thirds of the same prices lie between two of its steps. One twice as coarse as the market's isn't noticed. Prices adjusted for splits or dividends lie between steps as well; then the step is right.
- Changed: both stand among the warnings of the report, and `pineforge-live` has them on its screen as well. Where prices lie between two steps, the first of them is at `/diagnostics/price_step_not_given` or `/diagnostics/price_step_too_coarse`, as before.
- Fixed: a `variable_tick_size` table no longer passes for the price step of a script. A script has one step at every price, as on TradingView, where `syminfo.mintick` is today's. With a table alone it counts in 0.01, and the run now says so (`symbol_facts_by_default`). Name today's step as `mintick` beside the table.
- Added: a run warns once, at its start, when the script names an account currency such as `currency.EUR`, the symbol has another one and nobody handed in a rate between the two (`account_currency_rate_missing`, in the report and on the screen). Such a run counts 1 to 1, so sizes in percent of equity or in cash, profits and the equity can differ from TradingView's. Until now a backtest didn't say so; `pineforge-live` refuses such a script. Give the rates as `currency_rates` in the `--syminfo` file, or before the run with `strategy_set_currency_rate_series`; a rate of 1 says that 1 to 1 is meant. No value changes.
- Added: the run says it when the account can't pay for an entry or a plain order and refuses it whole, at its call or at its fill (`entries_not_paid_for`, in the report and on the screen). It says it once, with how many there were and of how many, the bar of the first one, the money that one needed and the money that was there. Until now such a run could end with 0 trades and say nothing about it. Trades and values are unchanged.
- Added: the run says it when the size of an entry or a plain order comes to less than the symbol's smallest quantity, so that it opens nothing (`entries_below_smallest_quantity`, in the report and on the screen). It says it once, with how many there were, the bar of the first one, what its size came to and the smallest quantity. Until now such an entry left no trace. Trades and values are unchanged.
- Added: a run says it once (`bars_stamped_on_another_date`) when the chart's days, weeks or months are stamped on another date than they open, by the exchange's clock, and the script asks for the weekday, the date or the clock of a bar. A US share's daily file with dates at midnight in UTC is such a file: there `dayofweek` is the day before, and a rule for Mondays works on Tuesdays. Stamp each bar at its opening. Trades and values are unchanged.
- Added: the warning `exchange_bars_stamped_at_a_close` also comes on charts of days, weeks and months beside weeks or months from a file whose prices aren't the chart's own, as without the dividends, if the run may read each of them as ending at its stamp although it opens there. Then a script could see prices up to a whole week or month too early. No value changes.
- Added: a run over history warns if nobody gave the hours of the chart's market and a chart of single days shows another symbol from after the close (`other_symbol_beside_daily_bars`, in the report and on the screen). Without hours the run takes the market for one round the clock. Each daily bar goes on to midnight then, in UTC if nobody gave the time zone either, and the script sees the other symbol up to there: beside a coin three hours or more behind the close of a share in New York. Until now the run said only that it had taken the hours by default. The warning comes where the files show it: the chart's days leave out the weekends and mostly open away from the last close, and the other symbol trades through midnight. Give the hours in `session` and the time zone in `timezone`. No value changes.
- Added: the run says it when `session_kind` is `extended` and the chart's file holds the regular hours alone (`no_bars_outside_regular_hours`, in the report and on the screen): on twenty days or more no bar opens outside them. Such a run never has `session.islastbar` on a regular bar, and with the whole day in `session` every day opens and ends at the wrong hour. Set `session_kind` to `regular` then and give `session` the regular hours, and those of the short days in `session_corrections`.
- Changed: the hint of the warning `whole_session_on_day_off` names both cases. If the exchange counts the date as a trading day of its own, take it off `session_holidays`; if it counts that trading for the next trading date, leave it there. Until now the hint gave the first half alone, and a date that is taken off wrongly can make requests show prices too early. The exchange's own daily bars, each a whole trading day, show which it is: they have one for the date in the first case alone.
- Added: on hours round the clock, such as `1700-1700`, the run says it when a closing print lies in front of a day off of `session_holidays` (`closing_print_before_day_off`, in the report and on the screen). The day off would open at the same moment. So the next trading day, its week and its month show the time of the print as their opening, for example in `time("D")`, in a backtest as well. A requested week or longer can come one chart bar late there, and on a chart of weeks a live run can trade otherwise than its backtest. A live run on a chart of days that is made of shorter bars stopped there in 2.0.2 and goes on now. Leave all closing prints out, of the feed and of the history file, and don't set `closing_prints`; then the openings are right.
- Fixed: the warning `other_symbol_beside_unlisted_day` names the day off of the other symbol where the night in front of it trades for the next day. It had named the trading day behind the day off, and it came also if you had told the run of the day off.
- Fixed: `pineforge-run` and `docker/run_json.py` say it when the record of another symbol (`--symbol-feeds`) lists its trading days one by one (`symbol_calendar_days` with `symbol_calendar_open:<i>` and `symbol_calendar_close:<i>`), and no longer hand these names to the strategy. That form counts for the chart's symbol alone. Until now nothing told of it, and such a list of 7,000 days held the run up for 19 seconds. Name all days off of that symbol in `session_holidays`, also those of the same year ahead of its first bar, such as 1 January, or all its trading days in `session_calendar`.
- Added: `pineforge-run` and `docker/run_json.py` name what stands inside a symbol's `syminfo_metadata` and sets nothing there, such as `mintick`, `pointvalue`, `qty_step`, `type` or `session_holidays`, once for each symbol on the screen (stderr) and in the report as `/diagnostics/syminfo_metadata_ignored`. Until now the run went on without these settings and said nothing. Write them beside `syminfo_metadata`, in the symbol's record.
- Changed: the hints on closing prints name both words, `last` and `all`, beside the numbers 1 and 2.

### Market profiles, settings and the container

- Added: market profiles. `--market-profile NAME` gives a run the hours, the price step and the other facts of a market, for all that your own `--syminfo` leaves open: in `pineforge-run`, in `pineforge-live` and in `docker/run_json.py`, and as `PINEFORGE_MARKET_PROFILE` in the container. What you say yourself counts first, name by name, and your own list of days off takes the place of the profile's. `--list-market-profiles` prints the names and `--show-market-profile NAME` the facts, in `pineforge-run` and in `pineforge-live`. There are eight: Taiwan's index future and TSMC's future, CME's futures on the S&P 500 and the Nasdaq-100, and US shares with and without early and late trading, all with their days off up to 2027 or 2028, and two of Binance's coins, which trade every day. `us-shares` is for the regular hours alone and for every chart of days or longer, `us-shares-extended` for minutes and hours with early and late bars. When the bars or the chart call for the other of the two, the run says so. The report has the profile, the day on which it was checked, the sum of its file, the names that you have set over it and whose days off counted (`applied_runtime.market_profile`). `pineforge-live` says the same at its start and keeps these facts in its ledger. With a profile that has no days off in it a live run counts each weekday as a trading day; over history the bars show the days on most markets. The report, the screen and the start of a live run say so, and the list of names says which profiles have none. Name all days off of your market in `session_holidays` then, also those of the same year ahead of your first bar, such as 1 January: with one date named every other weekday counts as a trading day. When a profile's days off end ahead of the last bar, the run says that, too.
- Among them is `binance-ethusdt-perpetual`, for Binance's perpetual contract on Ether. Its smallest quantity is the exchange's own. TradingView rounds the sizes of this contract to another step, so to compare with a chart there say the number that `syminfo.mincontract` has on it yourself (`mincontract`).
- Hours of single dates (`session_corrections`) that you name beside a market profile are joined with the profile's, date by date: what you say of a date counts, and the profile's other dates stay. To be rid of one of them, name it with the market's usual hours. The same goes for those on the line of `pineforge-live` beside the ones in your `--syminfo` file. Your own list of days off (`session_holidays`) takes the place of the profile's. The report says of each date whether it is the profile's or yours (`applied_runtime.market_profile.session_corrections`), and `pineforge-live` says at its start how many there are of each.
- Added: `pineforge-live run --syminfo FILE` reads the JSON file with the facts of a symbol that a backtest reads. A single `--syminfo NAME=VALUE` counts before the file.
- Fixed: `"closing_prints": true` in the file with a symbol's facts counts, as `1` does, and `"all"` as `2`. A backtest passed over both without a word. Any other text that is no number is refused by name now (`syminfo_unreadable`).
- Fixed: the container says what the converter warns of in a script, such as `syminfo.root`, which is `na` unless the run declares a value, or a request that names the ticker without its exchange. The screen (stderr) has a line for each warning that can move a value or a trade, with its place and its advice, and one line for all the calls that only draw. The report has them all, in `diagnostics.converter_warnings` ([report schema](docs/pages/report-schema.md)). Until now the container converted such a script without a word. `pineforge-run` and `docker/run_json.py` take the list with `--converter-warnings FILE` (pineforge-4pass/pineforge-codegen-oss#867).
- Fixed: the image compiles a strategy in a container of 256 MiB if its files lie on a disk with 1 GiB of free room. Below 1 GiB the compiler now puts most of its memory into files there, about 600 MiB. In 256 MiB that takes about a minute, in 512 MiB a little less than before, and the library is the same byte for byte. Until now the system could end the compiler in a container of less than 384 MiB. Without such a disk it still can, and a line says so.
- Changed: beside a memory limit, a memory plan or a record of the run, CSV bars can come through a pipe, in `pineforge-run`, in `docker/run_json.py` and as the history of `pineforge-live`. In a backtest a line of a CSV file can also have more than 64 KiB there. Until now both were refused. What comes through the pipe goes into a work file first. That file is gone before the strategy starts, or in a live run before the first new input. The result is that of a plain file. Where the work files are memory, such a pipe is still refused: write the bars into a plain file first.
- Fixed: `docker/run_json.py` stays inside a container that the system has limited also when the bars come through a pipe. With a disk for its work files, what has no room in memory goes to files, as it does for a run with a plain bar file. Until now the system could end such a run without a report.
- Docs: the page on settings says when to give `pricescale` and `minmove` instead of `mintick`: where one price step is several units of the last decimal, as 0.05 is with two decimals.

### Speed and memory

- Changed: a strategy that sends many orders at market in one calculation takes far less time. 5,000 of them on one bar took 1.02 seconds in 2.0.2 and take 0.18 now; 1,000 took 43 milliseconds and take 17. Trades and values are unchanged.
- Changed: a strategy that trades at market on every bar takes up to 3 percent less time. Trades and values are unchanged.
- Changed: an order that a script sends again at another price no longer moves the rows of all orders that wait behind it. A script that sends many orders anew on every bar, such as a grid that follows the price, takes less time. Results are unchanged.
- Changed: a price that reaches many waiting limits at once takes less time. The work for each fill no longer grows with the number of limits that still wait there. Results are unchanged.
- Changed: a strategy with `calc_on_order_fills` takes less time over history. Until now the run copied all that the script keeps at the opening of every bar and put it back ahead of every calculation, also on a bar where nothing filled. Now it makes the copy ahead of a bar's first calculation behind a fill, and none on all other bars. Trades and values are unchanged. Build your strategies again with this version to gain. In a C++ program that writes these steps itself, `snapshot_script_state` comes only on such a bar, and `restore_script_state` only behind a calculation ahead of the close. What such a program writes into the copied state between two calculations, as in `on_native_applied_event`, is there in the next one now; until now it was put back first.
- Changed: `ta.wma`, `ta.hma`, `ta.mfi` and `ta.cmo` with a length above 1,024 take far less time. `ta.wma(close, 5000)` over 416,792 one-minute bars takes 3.3 seconds in place of 16.3. Values are unchanged.
- Changed: a request for several days, such as `"2D"`, takes up to two fifths less time on a symbol with a list of all its trading days, and requests for other minutes up to an eighth less where the run makes its chart from minutes. Values are unchanged.
- Changed: runs on hours with several entries, such as `1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2`, mostly take less time. Values are unchanged.
- Changed: a price file as TradingView writes it, with its times in the column `time` in seconds, is read many rows at a time, as one with the column `timestamp` is. Until now `pineforge-run` and `docker/run_json.py` read it row by row, so a long file took longer. The bars and every refusal are the same. A file with dates in the column `time` is still read row by row.
- Fixed: with one memory limit for all stores, a list of all trading days that is named day by day (`symbol_calendar_open:<i>`, `symbol_calendar_close:<i>`) no longer holds up the run when the days come out of order, as from a file with sorted names. 4,500 days took 13 seconds. `pineforge-run` is faster with a long list that stands beside the symbol's other facts and not in `syminfo_metadata`, also without a limit.
- Changed: a live run with `--process-memory-limit` goes on when its script keeps more than the limit has room for, such as lists that grow with every bar. What finds no room goes to a file without a name in the folder of the work files (`TMPDIR`, else `/tmp`); where that folder is no disk, it lies in `/var/tmp` or beside the ledger. Orders, reports and ledger are those of a run without a limit. Until now such a run ended with exit status 1 when it had a receiver, a control directory, a status file or a feed by URL. Now it ends so only when its memory is used up and that disk has less than 64 MiB left, or with `PINEFORGE_HEAP_FILES=off` or `PINEFORGE_WORK_FILES=memory`. A run without a limit stays as it was.
- Fixed: a backtest that needs more memory than its limit no longer fills a disk that has little room. Until now all of its memory was moved into files at once when it was used up, also where a few MiB would have done. The run could then end because its work files or its report found no room on that disk. Now the last 64 MiB stay free for them as long as a smaller move will do, and after that the memory takes only as much as it needs. This holds for `pineforge-run`, for `docker/run_json.py` and for a program of your own that sets such a limit.
- Changed: at a limit near the smallest one, `--process-memory-limit` and `--container-memory-limit` leave the engine's stores 4 MiB more than their smallest sizes, in `pineforge-run`, `docker/run_json.py` and `pineforge-live`, if what the program has no room for can go to files. A script that trades all the time and uses the names of its orders again then reads and writes its files less than once for each trade. Until now a simple one did that 60 times for each trade, and a run with 416,792 trades took 73 seconds, 10.5 without a limit. A script that gives every entry a new name still does it at such a limit, 14 times for each trade after 200,000 names, because the run keeps them all: take `auto` for it, or let its names come back. The report stays as it was. The smallest limit is about 50 KB higher than in 2.0.0, because the program is larger.

### Programs of your own on the library, and tools

- Changed for C++ programs: each entry that `strategy_close` names without a number of its own (`callsite_token`) has a close of its own. In 2.0.0 and 2.0.2 all such calls were one close, so with `close_entries_rule = "FIFO"` only the last one of a calculation traded: after `strategy_close("A")` and `strategy_close("B")` the units of one entry stayed. 1.16.0 closed both at the next opening, but with orders on the close only the last one; now both trade there, too. The first of these orders has the id `Close entry(s) order strategy.close_0`, as before, the next one ends in `_1`. Nothing changes for a program that closes one entry at a time or gives each close a number, nor for a converted script. If you carry a script over by hand, give the same number to all closes of one written line: then only the last of them trades, as on TradingView.
- Added for C++ programs: the run says it when two calls of `strategy_close` for one entry, without a number of their own, close less than the program asks for. `closes_count_as_one` comes when the first still waits, mostly in the same calculation: the second takes its place. `entry_served_by_earlier_close` comes with `close_entries_rule = "ANY"` when such a call closes nothing, because an earlier one has closed a part of the entry; 1.16.0 closed a part of the rest there. Each comes once a run, in the report and on the screen, and says what to do. The warnings change no trade, and a converted script never brings them.
- Fixed for C++ programs: with one memory limit for all stores, a list of all trading days that was handed over with `set_symbol_calendar`, or a second run of a strategy without naming the days again, showed the week, month or longer bar in which the list begins as if it were already over, beside the exchange's own weeks or months also with a price that was still to come. The answers are the same with and without a limit now.
- Fixed: a C++ program that sends orders of its own beside a script trades a stop, a limit or a stop-limit at a price of exactly 0 where the price comes to it, as it does without a script, and its trail with a start of 0 waits for that price. Until now TradingView's rules for 0 held for these orders, too: a stop at 0 traded where the bar's path stopped next, together with the stops behind it, and such a trail ran from its call on. The script's own orders keep these rules.
- Fixed, in a program of your own on the library that hands over single trades: on hours with a night apart that name no days, such as `1900-0745,0830-1320`, a requested week comes with Friday's last bar, and so does a requested bar of several days that ends with a Friday. They came one bar late, with the first bar of the next week, and a strategy that reads them could trade one bar later than in its backtest. Whole bars were right before. `pineforge-live` refuses a script with requests on single trades.
- Fixed for programs of your own on the library: on hours with a break behind which a comma begins a new count, such as `0930-1200,1300-1600`, a live run on bars of three or four hours could go on over a missing bar without a word. It stops now and names the bar that is missing, as `pineforge-live` did before. With bars of other lengths it stopped, but often named none or a wrong one. Where the hours name their days and have a night, as `1900-0745,0830-1320:23456` does, and the bar that opens the night on Sunday's evening is missing, it names that one, and no longer one of Friday's evening.
- Fixed for programs of your own on the library: in a live run by single trades whose history has the chart's own bars, a request that the script makes while it runs has the print in the chart bar that a break cuts short, such as that of 13:15 on 15 minutes for corn. `pineforge-live` had it right.
- Changed for programs of your own on the library: on hours of several entries the facts (`session_day_at`, `in_session`, the interval of a bar) are those of the same days. If two hours are given for one date, those in `session_corrections` count and not the ones in the text. The facts of one entry stay as they were.
- Fixed: a run that gets no memory just when the C library reads its time zone no longer goes on in UTC without a word. The C library tells nobody when it can't read a zone. So the hours, days and sessions of such a run could be those of UTC, and those of later runs in the same program, too. It could happen under a limit for memory (`ulimit -d`, `ulimit -v`) in a program with several threads, or where its memory can't go to files. Now the zone is read once more if there is room by then. If not, the run ends with `out_of_memory`, and the next one reads its zone again.
- Fixed: a run ends with `Too many open files` when the C library can't read its time zone because the process has no free file descriptor (`ulimit -n`). Until now it went on in UTC and said nothing.
- Fixed: a program that sets `TZ` to the time zone of its run gets the run in that zone also without `tzset()`, as with `os.environ["TZ"] = "America/New_York"` in Python. Until now the run found its zone in `TZ` and left it at that, but the C library still had the zone from before. So hours, days and sessions could be those of that other zone.
- Changed: `PF_STREAM_ENGINE_LAYOUT_VERSION` is 40 (2.0.0 and 2.0.2 have 37). `pineforge-live` refuses a module that declares another layout than its own, so build your modules again with this version's headers.
- Changed: a strategy is graded `excellent` only if its list of trades is TradingView's list: every trade with the same side, the same bars, the same prices and the same size, none missing and none extra, and each profit to half a cent. Until now the prices and profits of nine trades in ten were enough. All 11,080 comparisons recorded for 2.0.0 are excellent by the new rule, too. `scripts/verify_corpus.py` says how many trades differ and names the first with both values, `--show-diffs N` the first N. The engine's trades are unchanged by this.
- Changed: `scripts/verify_corpus.py` no longer reads `expected_tier` nor `validation_overrides.expect_tv_match` in a strategy's `inputs.json`. Until now a list that failed was `anomaly` or `engine_only` with them, and both counted as passed. The two words stay in the line of counts, as zeros.
- Fixed: the parity scripts of a release have `program_route.py` among them, and look for `pineforge-run` beside the harness (`--harness-dir`, `PINEFORGE_PARITY_HARNESS_DIR`), where the image has it. So `run_strategy.py` hands its runs to the C++ program there, as it does in a checkout. Until now it said that the file is not installed and ran the strategy library in its own process, with the same results.
- Fixed: `run_strategy.py --runner docker` plays the released image also where a strategy's `inputs.json` names, for example, the time zone of its list of trades (`tv_trades_csv_tz`). It stopped there with "NEEDS installed entrypoint bytes", because the image starts with a small script of its own in front of the engine's. The image of 2.0.2 runs with these tools, too.
- Changed: the tutorial runs on a made-up week of prices, `tutorial/data/made_up_15m_7d.csv`: the same 672 bars for everybody. The week of real prices, `btcusdt_15m_7d.csv`, is no longer in the repository. If a script of yours loads it from `main`, take the new file, or let `tutorial/data/fetch_btcusdt.py` fetch such a week.

### Still open, and one correction

- **Worse or slower than in 2.0.2:**
  - The run stops now and says why, where 2.0.2 went on with such a file or setting. What to do with each: Times that aren't in milliseconds, or a day alone: write the time at which each bar opens, in milliseconds; the message says by what to divide or multiply. A row with more or fewer cells than the header has names, a quotation mark that is never closed, two columns of one name that differ: mend the line that the message names, and give each column a name of its own. A price of 0: leave the row out, or say `"trades_at_zero": true` if your market trades there. `closing_prints` as a text that is neither a number nor `true`, `false`, `last` or `all`: write one of these. `pineforge-live` with `closing_prints` as `1` or `true`, on hours with a break: say `last` or `all`.
  - In rare cases a request shows a price one to a few bars too early where 2.0.2 didn't. We know of about ten kinds, each with something that nobody has told the run, or with a file that is dated or cut otherwise than by the trading days of its market. The run warns of most of them. Those that can be named stand below.
  - Where nobody has named the days off, a requested day, week or month in front of one can come a day late, and the run doesn't say so in every case. Name all days off, or take a market profile that has them.
  - A chart that comes in as ready days, weeks or months, beside files that are cut at a midnight: next to a day off that nobody has named, or on which the market traded all the same, a request can show a close one chart bar too early, and no warning says so. Kuala Lumpur's palm oil has it on a chart of hours, too, if nothing is named: `M` was too early on 22 bars there, in 2.0.2 on 11. Name all days off, and each day that trades out of turn with its hours.
  - On a chart of calendar days of Moscow's futures, whose Monday begins on the Saturday before it, stamp each day at its first trade, or lay the exchange's months beside it (`own_feeds`), stamped where each opens. Without that a month whose last day is a Monday comes wrong, and no warning says so. Without a file it has Saturday's close, and keeps it for the whole month behind it; there 2.0.2 was right. Beside a file of days alone two bars show its close too early, on that Saturday and Sunday; beside the exchange's own days 2.0.2 had 28 such bars.
  - On Moscow's hours, weeks that a program has made of exported days, as pandas does: on a chart of days a request for `W` is up to three days too early, and no warning says so. In 2.0.2 it was so where the chart's days are stamped at their openings, now also where they bear a date alone. Hand in no such file: then the run makes the weeks itself.
  - Moscow, the last week of April 2026, if nobody has named 1 May as a day off and no file of weeks is there: a request for `W` with `lookahead` and without `[1]` shows the end of its week from the first bar on by its nature, and there it shows an end behind that day off; 2.0.2 had that of 30 April. On a chart of ready days no warning says so. Name the day, or lay the exchange's weeks beside the chart.
  - On hours round the clock, such as `1700-1700`, if your file has a bar at the very minute of Friday's close: a request for `D` can show that Friday's price one minute too early, and on a chart of several days one bar late; other requests next to that bar can be one bar off, too. No warning says so. Leave that bar out of the file.
  - A day off that you have named and on which the market traded all the same, without its hours: behind it charts of two and three days can be a day off their place to the end of the year, where 2.0.2 was right. The run says so (`whole_session_on_day_off`) and tells what to write: that day with its hours in `session_corrections`. We know it of India: 21 October 2025 for shares and the index, 26 February 2025 for natural gas. The next release is to mend it.
  - A special trading day that nobody has named, such as India's evening session of 1 November 2024: on a chart of two or three days that the run makes of shorter bars, `D` can show that session's price one bar too early. The run warns of it (`weekday_without_bars_counted`). Name such a day with its hours in `session_corrections`.
  - A day that you have named as off and on which the market opened in the evening all the same, such as 31 March 2025 and 31 March 2026 for India's natural gas, beside another source's file of months: on a chart of hours a request for `M` can show the month's close up to three days too early. The run warns of it only where that file bears dates without times (`request_ended_next_day`). Give each such day its hours in `session_corrections`.
  - Taiwan's index future, beside months from a file that bear dates without times: on a chart of hours the end of October 2024, ahead of the typhoon day, comes 14 hours late. The run warns of it (`request_ended_next_day`). Leave that file out: then the run makes the months itself.
  - Taiwan's stock futures, if the data begin in the middle of a week, beside a file of weeks that bear dates without times and the chart's own prices: a request for `W` is `na` until the second week is over, on a chart of hours for about 68 bars. In 2.0.2 the first week showed after 13. Without such a file it was so in 2.0.2 as well. Every later week is right, and nothing that you can set helps.
  - Moscow's special trading days, if nobody has named them, beside a file of weeks that bear dates without times: on a chart of ready days a request for `W` was too early on 5 bars of 755 in our test, in 2.0.2 on 4. No warning says so. Leave that file out, and name these days with their hours in `session_corrections`.
  - On a market that trades from Sunday to Thursday, a chart of ready days that bear a date alone, beside a file of weeks that are stamped where they open: some of the weeks come three days late, and no warning names it. Give the days of the chart the time at which they open, or the weeks the date of their Sunday alone: then all of them are right.
  - On a market that trades from Sunday to Thursday, such as Riyadh's shares, the bars of a chart of `2D` or `3D` can begin a day off their place. Use `D` or `W` there.
  - Leave out a file of hours that a program has cut by the clock and not by the market's hours (`own_feeds`), such as `240` from midnight in UTC on: then the run makes these bars itself, from the opening on. With such a file only its very first bar can show a price too early now, but many bars come one later than in 2.0.2, and no warning says so. In our test on two futures markets with an evening session a request for `240` was a bar late on 57 of 100 bars of the chart; 2.0.2 was too early on 42 and late on 2.
  - A chart from a file that lacks a bar, beside the exchange's own daily bars: a requested week or month that ends beside the missing bar can come one bar late, and no warning says so. It is so beside daily bars that are stamped at their closes, if the chart's are stamped at their openings or with their dates (2.0.2 showed a price from the future there about as often), and on a chart of `2D` or `3D` bars that are stamped at their closes. A chart of weeks that lacks one can still show a requested month on the bar in front of the gap, up to a week too early, as in 2.0.2. Stamp both files at their openings, or hand in the missing bar.
  - The exchange's own days, stamped at their openings, beside a chart of days that bear their trading date, with no market named at all (`symbol_facts_by_default` in the report), if the market opens on the evening before, such as S&P 500 futures, currencies or Taiwan's index futures: a requested week mostly comes a week late, and a month a month late. In our test `W` was right on 10 of 514 bars and `M` on 178, in 2.0.2 on 411 and 487. Name the market: then both are right.
  - The first bars of the data, ahead of their first whole week or month: a week or a month that the data cut is `na` until it is over beside a daily file, as in 2.0.2; in two of 43 files of our test, both from India, 2.0.2 showed it. Let the data begin some weeks earlier. And on Osaka's futures with their hours in one entry, on a chart of ready days beside files that bear dates without times, `close[1]` of `W` with `lookahead` gives the first day of the data as a week that is over, on the second bar; 2.0.2 had `na`. No price comes from the future there, and the run says `session_days_not_named`: write the hours with their weekdays, and it isn't so.
  - On a market that trades round the clock, such as a coin, date each week of a file by its Monday. If the weeks bear the Sunday in front of them, as pandas writes them with `label="left"`, a chart of days shows the last week's close (`close[1]` with `lookahead`) a day too early, on that Sunday, and no warning says so: in our test on 103 of 729 bars. In 2.0.2 it was so only where the chart's timeframe was named.
  - The same chart beside weeks that are dated by the Sunday that ends them, as pandas' `resample("W")` writes them: a week comes a day late, on the Monday, and months beside them that are dated by the first day of the next one come a month late. In 2.0.2 it was so only where the chart's timeframe was named. The run says so (`bars_carry_dates_alone`). Date each week by its Monday and each month by its own first day.
  - A chart of months that are dated by their last day, as pandas' `resample("ME")` dates them, beside the exchange's own days: a request for `D` can show a day of the next month, up to a month too early. In our test it was so for 8 months of 18, in 2.0.2 for 4. The run says so (`chart_bars_stamped_ahead`). Date each month by its first day.
  - `time()` and `time_close()` of days, weeks and months next to a day off or a special trading day that nobody has named can name another day. No price is wrong. Name such days, and a special one with its hours.
  - Beside the exchange's own file of longer bars, where that file ends ahead of your chart or has a hole: one or two of the longer bars at that place can come a bar late, and the run doesn't say so. It is so only where the day's close cuts the last of these bars short and the next trading day opens soon behind it, such as 240 minutes on Taiwan's futures or 75 minutes on a market round the clock. Let the file reach as far as your chart does, and leave no hole in it.
  - A chart of two or three days (`2D`, `3D`) that the run makes of hours or days, on a market with a night session, such as Shanghai's futures (`0900-1500,2100-0230`), if you haven't named its days off: behind such a day its bars can begin a day off their place. The run warns of it each time (`untold_days_without_bars`). With the days off named the chart is right.
  - In Sydney, on a daily chart made of hours, where the list of all trading days ends ahead of the data: the first week behind its end comes a bar late or a bar too soon. The run says so (`listed_days_end_early`). Let the list reach to the end.
  - In Moscow around 1 May 2026, on a chart of ready days beside a file of weeks that bear dates without times: a requested week comes up to two bars late, also with every day off named. The run says so then (`request_ended_next_day`). Stamp each week where it opens: then all of it is right.
  - With hours whose later part is written first, such as `1300-1600,0930-1200`, `session.isfirstbar` and `session.islastbar` are true on other bars than in 2.0.2 if the chart also has bars outside these hours. Write the parts in the order of the clock, `0930-1200,1300-1600`: then both are true on the same bars as in 2.0.2.
  - `session.islastbar` in a request for another symbol within the day: on a day that ends early and that only this symbol's own daily file shows, no bar has it. In 2.0.2 the day's last bar had it. Name the day with its hours in `session_corrections` of that symbol, and it has it again. No warning says so.
  - Live runs whose feed sends closing prints in front of a break inside the day, or at Friday's close round the clock, and that aren't told so: they can differ from their backtests now, also where they didn't in 2.0.2. The first such print is named (`live_input_at_a_close`). Set `closing_prints` to `last` if the feed sends only the print at each day's last close, and to `all` if it sends one in front of every break as well. Round the clock leave the prints out, of the feed and of the history file.
  - Live runs on Taiwan's futures by single trades, on a chart of a day or longer, with the hours written with the day session first: the trading day begins with its night now, so a run that begins in the morning begins inside a trading day and can differ from its backtest. What a start inside a chart bar does stands in [streaming](docs/pages/streaming.md).
  - A request for another symbol's days, from a file without the column `time_close`, where that symbol's day opens on the evening before: if nobody traded on a day off, the bar in front of it comes a day late. In 2.0.2 it came in time. With a column `time_close` it does, but not where a day lasts exactly 24 hours, as round the clock.
  - A live chart of weeks or months made of shorter bars leaves out a Saturday or a Sunday that trades and that nobody has named, if the hours name no days. The run says so (`bars_in_no_chart_bar`).
  - Slower: a request beside a file of weeks or months takes 5 to 32 percent longer, and 46 where each week is dated by its Friday. Beside a file of days or hours it is up to 24 percent. In none of our runs was that more than a twentieth of a second.
  - Slower: a chart of minutes with early and late rows, by up to a tenth, where the hours differ from one weekday to another: about 0.1 seconds for a year.
  - Slower: requests for `D` or longer, by up to 60 percent, where Monday opens at another hour than the other days, the hours leave no pause and a day off is named. On a year of 5 minutes one request took a third of a second longer, and fourteen took two seconds. Other hours round the clock have nothing of it.
  - Slower: a strategy that uses `ta.vwap`, by about 6 percent on hours round the clock whose Monday opens at another hour than the other days, with days off named.
- Still open in live runs, as in 2.0.2 (#1810):
  - On hours round the clock, such as `1700-1700`, a chart of single days made of shorter bars gives Friday's closing print a bar of its own. If the script requests a week there, leave that print out.
  - In a program of your own on the library a request with `lookahead` can come early on hours that have a `U`: write the comma. `pineforge-live` refuses such scripts at their start.
- Still open, as in 2.0.2 (#1807, #1809): with the opening time or the date in the file and the market's facts named, none of the usual questions for the last day, week or month showed a price from the future in the markets that we play. Without them it can happen: on the evening of Diwali 2022 on India's index, in the night of 11 February 2026 on Taiwan's futures and on 4 July 2025 on those of the S&P 500, if nobody has named these days with their hours. And it can happen on a chart of weeks from a file in which several months are missing: the first week behind the hole can show its month too early, without a warning. Hand in the missing bars, or let the data begin behind the hole.
- What we know to be open stands in the lists #1805 to #1812, with what helps until it is mended. Rarer forms that only our own check has found stand in `tests/calendar_answers_known.hpp`.
- Corrected in the list of known issues of 2.0.0 below: `time("3D")` on a bar behind a listed early close is no fault, Pine gives the running period there, too. And three kinds of request that the list called slower than in 1.16.0 are faster. We had timed them with programs of our own; now each version ran what its own converter writes. Requests of several days or weeks on a chart of days take 0.26 to 0.84 of 1.16.0's time, `request.security_lower_tf` 0.26 to 0.45, and sixteen requests of the day on night hours less than a tenth.

## 2.0.2 — 2026-12-25

- This release changes live runs. Every backtest gives the trades that it gave with 2.0.0.
- Fixed: a live run whose feed sends closing prints (`closing_prints`: one more bar, or trades, stamped at the close) shows requested bars as its backtest does, but for what is still open (below). In a timeframe below a day whose last bar the close cuts short, such as an hour on `0930-1600`, that bar had counted as finished one chart bar too early, without its print; for a timeframe that the chart's doesn't divide, such as 45 minutes on a chart of 30, this was so in the warmup, too. A script that trades by such a request had other trades than its backtest. The bar waits for the print at the day's last close now. When `pineforge-live` refuses such a print and names `closing_prints=1`, look at the lines "Still open" first: on some charts all prints have to stay out. On the others set it, and leave the prints in front of a break inside the trading day out of the feed. For a feed without closing prints this changes nothing (#1810).
- Fixed: on a market with a day and a night whose hours begin with the day, such as `0845-1345,1500-0500`, a live run makes the same requested bars of two and three days as its backtest, and in a program of your own on the library such bars of the chart as well. The bar in which the run went live had had a day too many, and every later one had begun a day late, also without closing prints; in `pineforge-live` the requested bar that ends with a Friday showed only on Tuesday. Hours that begin with the night were right (#1810).
- Fixed for programs of your own on the library: on a chart of two or three days a live run calculates a bar that ends with a Friday with Friday's last row, also on hours such as `1900-0745,0830-1320` (a comma, no day numbers). If the program pushed its bars and didn't tell the time, that bar had come only with Sunday evening's first row: its values were right, the script's orders one row late. `pineforge-live` had it right. On such a chart a run whose rows have shown Sunday's evening now refuses a row on the evening of a Friday that ends a bar (#1810).
- Added: `pineforge-live` writes the engine's warnings to the screen (stderr), each once: those of the warmup and the recorded inputs before the first new input, a later one behind the input that brought it. Until now a live run gave none of them, such as `symbol_facts_by_default`, `listed_days_begin_late` or `request_bars_not_loaded`.
- Added: the warning `live_input_at_a_close`, once in a live run and on the screen of `pineforge-live`. It names the first trade, or the first bar of the chart's own timeframe, that is stamped where trading ends, such as at 16:00 on `0930-1600`, if nobody said that the feed sends closing prints; in a run that was told, the first print in front of a break inside the trading day. It says what to do. Until now such a run went on without a word, although its requests, and with them trades, can differ from those of its backtest. The warning changes no value and stops no run.
- Fixed: `benchmarks/compare.py` reads the trade list of every engine by the same rules. It had left out PineForge's trades after the last entry of the list that all are compared with, but not those of other engines, and it asked every list for a column that only PineForge's have. PyneCore, started at the first bar of the price file, has 83 of the public 100 excellent by it and not 81, against the lists of September.
- Still open: one kind of print still stays out of the feed, on every chart: the one in front of a break inside the trading day, such as noon in Hong Kong, 5:00 in the morning on Taiwan's futures with the night first, 7:45 for corn, wheat and soybeans, and noon on American index futures on a holiday that halts there. The print at the day's last close may come, on a day that closes early as well, but not on the charts of the next two lines, and not beside a list of all trading days in a program of your own (below). When one comes in front of a break, the run says so on the screen (#1810).
- Still open: where a break inside the trading day cuts a bar of the chart short, a run with `closing_prints` gives the script that bar only with the first row behind the break, every day, as in 2.0.0: its values are right, but its orders go out that much later. So it is on charts of 45, 60, 90, 120, 180 and 240 minutes for shares in Hong Kong, of 30, 60, 90, 120, 180 and 240 for corn, wheat and soybeans, of 15, 30, 45, 60, 90, 120, 180 and 240 for Taiwan's share futures and of 45, 90, 180 and 240 for its index future, both with the night first. There leave all closing prints out of the feed, and don't set `closing_prints`, also if the program asks you to (#1810).
- Still open: on a market that trades round the clock from Sunday evening to Friday, with hours such as `1700-1700` (currencies, gold at some brokers), the print at Friday's close parts a live run from its backtest if the script requests a week, as in 2.0.0. In a program of your own on the library other requests can be hit, too, or the run stops. There leave all closing prints out of the feed, and don't set `closing_prints`, also if the program asks you to (#1810).
- Still open: set `closing_prints` only if your feed sends a print at every day's last close. If it is set and the print doesn't come, on one day or ever, the run waits for it: what ends with that day comes one bar late, and the strategy can make other trades than its backtest; with 2.0.2 also if it requests an hour on a 15-minute chart, which 2.0.0 had right. If a print is missing, hand it in yourself: one more bar, stamped at the close, with the last price and volume 0, in the feed and in the history file. In our test every trade was the backtest's again. If the real one still comes behind it, leave it out: a second bar at the same close stops the run (#1810).
- Still open: a request that isn't a multiple of the chart's timeframe, such as an hour on a chart of 45 minutes, 45 minutes on one of 30 or 90 on one of 60, with a feed of finer bars: `pineforge-live` makes it from the chart's bars, a backtest over the finer bars from those, so the trades differ, in 2.0.2 as in 2.0.0. 2.0.2 says so on the screen (`request_timeframe_not_multiple`). Test over bars of the chart's own timeframe, then every trade is the same; or request a multiple (#1810).
- Still open, in a program of your own on the library (`pineforge-live` has it right): beside a list of all trading days (`symbol_calendar_days`) a request in the chart's own timeframe lacks the closing print where the chart's last bar holds it, such as `"45"` on a chart of 45 minutes or `"240"` on one of 240 for `0930-1600`, as in 2.0.0. There leave all prints out of the feed, and don't set `closing_prints`. Where the print makes a chart bar of its own, as on 5, 15 and 30 minutes, it may come (#1810).
- Still open: on a chart of two, three or five days `pineforge-live` counts all days from 1 January, those without trading too, and its backtest the dates that trade, as in 2.0.0. So the live run has other bars, on every market that has days without trading: don't run such a chart live with it. Markets that never close (`24x7`) are right if the history file begins with the first bar of a chart bar, counted from 1 January. So are charts of up to a day, and those of weeks and months if the hours name the weekdays, such as `0930-1600:23456`. So are requests of `2D` and `3D`, if the hours of a market with a night begin with that night (#1810).
- Still open: with hours that begin with the day, such as `0845-1345,1500-0500`, a live run shows a requested bar of two or three days that ends with a Friday one row late, and beside a day off its bars and requests can differ from the backtest's. A backtest has two faults there, as in 2.0.2: a day off that you name (`session_holidays`) can cut a trading day beside it in two on a chart made of shorter bars, and a daily bar stamped at midnight counts for the trading day before, so a week ends with the next Monday's bar. With the night first, `1500-0500,0845-1345`, it follows its backtest, but for the print at the end of the night, which stays out (#1810).
- Still open, in a program of your own on the library (`pineforge-live` refuses such scripts at their start): behind a start at a day's close a request of `close[1]` with `lookahead = barmerge.lookahead_on` for a timeframe below a day is one bar too old until the first of its bars is over, and with single trades and hours that have a `U` and name their days, such as `1500-0500U0845-1345:23456`, a requested day can come early. With the comma it doesn't, but for corn, wheat and soybeans (`1900-0745,0830-1320`) on a chart of 15 minutes whose bars the run makes of these trades, with closing prints (#1810).

## 2.0.0 — 2026-12-25

- Changed: `scripts/run_strategy.py` now uses `pineforge-run` by default when it is available and supports the whole run. Otherwise it uses ctypes and tells you why. Use `--runner ctypes` or set `PINEFORGE_STRATEGY_RUNNER=ctypes` to keep the old behavior.
- Added: `pineforge-run` reads a second, finer feed (`--aux-security-finer-feed` with `--aux-security-finer-input-tf`) and, for the bar magnifier, the chart's own bars (`--magnifier-chart`). The index of `--symbol-feeds` can name further columns of a feed and recorded values of a request. `--trade-totals PATH` writes the running totals of the trades to a file of its own. The [runner guide](runner/README.md) has the details.
- Added: `bars_outside_named_hours` warns once when an intraday chart has bars outside its session, or when a chart of days, weeks or months that the run joins from shorter bars leaves such bars out. A chart with bars before the open or after the close gives the run's `session` the hours the chart covers and sets `session_kind` to `extended`: a day then begins with the first early bar, and early and late bars count in a requested day, week or month if the run has no `regular_hours`.
- Added: `pineforge-run` and `docker/run_json.py` also write a run's warnings of a wrong or untold day to the screen (stderr) when the run has ended well, one line each with the words of their `hint`: `bars_on_unnamed_day`, `bars_outside_named_hours`, `bars_stamped_at_their_end`, `chart_bars_stamped_ahead`, `days_cut_elsewhere`, `days_stamped_at_a_close`, `exchange_bars_stamped_at_a_close`, `other_symbol_beside_daily_bars`, `other_symbol_beside_unlisted_day`, `other_symbol_stamped_early`, `other_symbol_stamped_late`, `weekday_without_bars_counted` and `whole_session_on_day_off`. The report has them as before.
- Added: a run warns once, `quantity_step_missing`, when the strategy sizes its orders in percent of equity or in cash and the run names no quantity step. Without one a size keeps six significant digits, and the trades can differ from a chart in the last digits.
- Added: the run warning `symbol_facts_by_default` names the facts of the symbol that nobody gave and the values that the run used for them: hours `24x7`, time zone `UTC`, price step 0.01, point value 1, currency USD. Its `hint` says how to give them. It comes once, in a live run too. A fact that you give counts as given, also when it equals the default.
- Added: a run warns once, `session_days_not_named`, when its hours put a night before the day, such as `1900-0745,0830-1320`, and name no days: Friday's evening and Sunday's are then both open. Write `U` for the comma if the market trades on Sunday evening, or name the days. The warning also comes when only a requested symbol has such hours (#1718).
- Added: `listed_days_begin_late` warns once, in the report, when the list of all trading days (`symbol_calendar_days`) begins behind the run's first bar and the chart or a request has several days, weeks or months. The first week, month or quarter, or another bar of several days, can come out wrong then, also with a price that is still to come. Begin the list a year before the first bar, with every trading day and no day off in it. In a list that begins exactly with the first bar, a week or a month that the data cut off counts as a whole one. For the time before a market began, name the days on which it would have traded. With a day off ahead of the list in `session_holidays` the warning stays away, and so it does if the list begins inside the first bar of a chart from a file of weeks or months; the first bars can come out wrong there, too.
- Added: a run over history that counts several days, as for `"8D"`, warns once with the code `weekday_without_bars_counted` when a weekday had no bar and counted all the same. If the market was closed on it, name it in `session_holidays`. The same code comes on a chart of weeks or months that the run joins from shorter bars, if nobody told it a day off and one of these chart bars opens on a weekday without a bar: a trade at that opening has the date of a day on which nothing traded.
- Added: `weekday_without_bars_counted` also comes once in a run from daily bars, if a requested week or month, or a chart of these, can hold the first day of the next one. When a Friday was off and nobody told the run, Monday's bar can have the stamp that Friday's would have: on hours with a night in front of the day, such as `1500-0500,0845-1345`, and for futures whose exchange joins a holiday with the next trading date. The warning names both dates. Name the day off in `session_holidays`. It also comes where a chart is run from weeks or months and a request for the exchange's days without `lookahead` can show the price of the next chart bar's first day. Name the day off there, too.
- Added: a run over history that requests another symbol, also inside a request of the chart's own, warns once where nobody told it of days off or early closes: `other_symbol_beside_daily_bars` if the chart's bars can't show them, `other_symbol_beside_unlisted_day` if they stop early on some date. On a day that closed early the script sees the other symbol up to the usual close; with daily bars it was so in 1.16.0, too. Name days off in `session_holidays` and short days with their hours in `session_corrections`. With `lookahead` on, `other_symbol_beside_unlisted_day` also comes if the other symbol's file has no trades on a date of its own hours: the day behind that date, or a week or a month that begins with it, can show before its first trade. Name that symbol's days off in its own `session_holidays`.
- Added: `other_symbol_stamped_late` warns once if a request with `lookahead` shows days, weeks or months of another symbol late, because they are stamped inside its trading day, as at midnight beside the hours `1800-1700`. Such a bar shows only from its stamp on, unless the file gives the close of each day (`time_close`) and these closes show that it isn't cut there. The warning names the opening, the stamp and the minutes between them. Stamp each bar at its opening.
- Added: `other_symbol_stamped_early` warns once if a request with `lookahead` shows a day, a week or a month of another symbol before its market opens. A file can stamp such a bar while that market is shut, as at 17:00 beside the hours `1800-1700`, and the bar shows from its stamp on. The warning names the stamp, the next opening and the minutes between them. Stamp each bar at its opening.
- Added: `bars_stamped_at_their_end` warns once when a script requests another symbol and the chart's bars of minutes or hours carry the time of their end. Every bar then sees the other symbol one bar ahead, as in 1.16.0, and the results can't be trusted. By its times alone the run can tell such a file only on hours that have a close. Without another symbol it appears where the prices of an auxiliary feed show such a file: the times of its bars are one bar late then, and requests show prices from behind the close of the script's own bar.
- Added: `whole_session_on_day_off` warns once when `session_holidays` names a date on which the run's own bars, shorter than a day, fill all of the usual hours. These bars count for the next trading day, and a request with `lookahead` shows that day's price on them. If the exchange counts the date as a trading day of its own, take it off the list. The warning gives the number of such dates and the earliest of them. On daily bars it comes if a week or a month ends with the bar of such a date, because a request with `lookahead` shows the price of the next week or month on it.
- Added: `chart_bars_stamped_ahead` warns once when a chart of weeks or months is stamped in the pause ahead of its session, such as 17:00 on a Sunday beside `1800-1700`, and a request for days with `lookahead` reads the exchange's own daily bars, stamped at their opening. Such a request goes by the chart bar's stamp and can show the day before the week or the month. Stamp both files the same way.
- Added: `days_cut_elsewhere` warns once when a request reads the exchange's own days, weeks or months from a file that the midnight of another place cuts, such as 16:00 UTC for Taiwan and Hong Kong, and nothing shows the run where. The script can see prices up to a day, a week or a month too early then, and the results can't be trusted. Leave the file out, and the run makes its days, weeks and months from the chart's own bars, or cut the file where the market's hours open. It also comes for whole trading days, weeks or months whose stamps another place's clock has written, if the run counts them for another trading day or shows them only from the stamp on. The hint names the first such stamp, its opening and the hours between the two. It comes, too, where the run's own daily bars are cut inside a session and the exchange's own week or month ends inside one of them, so that it shows one daily bar early. It also comes where only the volumes, the highs and the lows of the file show the cut, beside openings and closes of the exchange's own, as from its auctions.
- Added: `scripts/run_strategy.py` also writes `engine_trades_full.csv`: the trade list with prices, quantities and money values at full precision.
- Added: `scripts/run_strategy.py` takes a symbol's days off and short days from `inputs.json`, as `session_holidays` and `session_corrections` in `runtime_overrides`, in the forms of the `--syminfo` file. It ignored these names before. A list or a date that cannot be used stops the run.
- Fixed: `parity_profile` in a folder's `inputs.json` stays with the verifier. The runner handed it to the script as an input, which the image refuses.
- Changed: `scripts/verify_corpus.py` judges in steps of the market and has one rule for every strategy, the one behind our scoreboard. For `excellent` a size may be half a quantity step off, and at a strategy's 90th percentile a price half a price step, and the profit what half a step is worth for the size of the trade. The corpus names its steps in `market.json`, a folder of your own in `inputs.json` under `runtime_overrides`, as `mintick`, `pointvalue` and `qty_step`. Where one is missing, the verifier judges in percent and says so. 1.16.0 allowed 0.01% of the price, or 0.02% for the exits of a strategy with a trailing stop, and 1% of the profit.
- Added: `PINEFORGE_PROFILE` compiles the libraries from counts of a training run, with GCC 10 or newer. A bar then takes less time; results are unchanged. The page Install says how. Without it every build stays as it was.
- Changed: a comparison without a recorded range begins at the first bar of the price file and runs once. When the strategy enters before the first trade of the list it is compared with, the runner says so. To begin later, declare `ohlcv_start_ms` in `inputs.json`; the runner's usage example shows this instead of `--disable-trading-before-window`.
- Changed: `scripts/run_strategy.py` writes every trade of a run that has no recorded trade list beside it, and such a run no longer needs the public corpus. 1.16.0 left out each trade that began before 20 April 2025 or after 4 May 2026, unless `--no-trim-output` was given. Without a trade list, `--disable-trading-before-window` now needs `--emit-window-ohlcv`.
- Changed: `scripts/run_strategy.py` takes finer bars for a script with `use_bar_magnifier = true` only from the file that `PINEFORGE_RUN_MAGNIFIER_FEED` names. With `PINEFORGE_CORPUS_PARITY=1`, 1.16.0 also chose a one-minute file by itself for two charts of the public corpus.
- Removed: four settings of 1.x in `inputs.json`. A run whose `runtime_overrides` gives `security_chart_only_range`, `chart_ema_na_warmup`, `security_range_start_na_warmup` or `session_legs` now stops before its first bar, and the error says what to give instead.
- Fixed: `scripts/run_strategy.py` ends a compared run with the bar that opens at the end of the recorded range. 1.16.0 stopped before that bar when the record of the range had `openTradeNumbers`.
- Added: `scripts/verify_corpus.py` reads `tv_trades_cut_end_ms` from `inputs.json`, the time at which a recorded trade list was cut. A trade that ended then or later is compared on neither side, and the verifier prints it.
- Fixed: `benchmarks/run_all.sh` runs to its reports on Linux. It gave the flag of Apple's linker to every system, so on Linux it stopped at the indicator program, in front of the reports.
- Added: `scripts/run_strategy.py --old-library` runs a library whose converter didn't export the names of the script's inputs yet, also if its `inputs.json` has words such as `_comment`. `benchmarks/run_all.sh` runs its hundred public strategies so. By itself it tells their runs nothing about the market, like those of the other engines; with `TELL_MARKET=1` it names the first bar and the market's smallest quantity, and the reports have names of their own.
- Changed: `scripts/run_strategy.py` takes the smallest contract of a corpus strategy from the corpus's `market.json` when `inputs.json` names none. The script's own table of nine markets is gone. A strategy on other prices names the number itself, and the run says so where it is missing.
- Changed: the work a run does for each new trade no longer grows with the number of trades before it. Results are unchanged.
- Changed: cancelling an order no longer reads every waiting order again. A run that keeps hundreds of orders waiting and changes some of them on every bar takes less time. Results are unchanged.
- Fixed: where a session's hours end a day inside a chart bar, the plan of a date range counts that bar as the run does; it counted one chart bar more.
- Changed: with many open lots, a price reaches only the lots for which it is a new high or low. Results are unchanged.
- Changed: a script that holds thousands of open lots takes much less time. A fill no longer looks up every open lot. Results are unchanged.
- Changed: `strategy.close` goes straight to the open lots of its name, and `strategy.exit` with a `from_entry` no longer reads every waiting order, also while its entry still waits. A script that opens many lots, each under a name of its own, and sends an exit for each on every bar takes much less time. Results are unchanged.
- Changed: a `strategy.exit` that is called again with nothing new but its prices moves the orders of its open lots to them and no longer makes each lot's exit anew. A script that moves one exit for a hundred open lots on every bar takes less than half its time on 1.16.0. Results are unchanged.
- Changed: correcting a waiting order with `strategy.entry` or `strategy.order` no longer reads every waiting order. A script that keeps many orders waiting and sends all of them again on every bar takes much less time. Results are unchanged.
- Changed: in a run over history, bars on which nothing trades can now go by together. A script still calculates on each of them, a native program is still called there, and both read the same values as before. Such runs take less time; a C++ program that does little on most bars takes much less. Results are unchanged.
- Changed: a price no longer reads an index of the waiting orders, and an order that starts or stops waiting no longer changes one. A run with many waiting orders takes less time. Results are unchanged.
- Changed: a price no longer writes to the waiting entry orders that it does not reach. A run that keeps many of them takes less time. Results are unchanged.
- Changed: the tables of waiting orders, open lots and exits go to a work file above 256 MiB, or above the share that a memory limit leaves for them; 1.16.0 kept their rows in memory, however many there were. Results are unchanged. Their names and comments of more than 15 characters have no file of their own: rows make room for them, and no run ends because they take more than their share.
- Changed: the maps of a script stay in memory up to 256 MiB for each run, and only what doesn't fit goes to temporary storage. With a memory limit they stay in memory up to a part of what it leaves for the script: 2.3 MiB with `--process-memory-limit auto`. Results are unchanged.
- Changed: reading and changing a map takes less time while it is in memory. So does a `ScriptArray` or a `ScriptString` of a strategy in C++, and an array moves its values in stretches instead of one by one. Results are unchanged.
- Changed: eleven cache kinds have no effect any more, because the stores that they paid for are gone: the ten from `PF_CACHE_KIND_TRADE_PAGES` (2) to `PF_CACHE_KIND_POSITION_TAIL_PAGES` (11), and `PF_CACHE_KIND_PROJECTION_EXIT_PAGES` (19). In C++ they are the fields of `CacheDefaults` with the same names, such as `trade_pages`. A descriptor that names one is still accepted. A run needs at least 71 KiB less memory.
- Changed: a run with finer bars makes their digest only when it records state hashes. Results are unchanged.
- Changed: a run that writes its report while it runs, for a script that never reads its closed trades by number, no longer makes a new store of decoded trades each time it gives closed trades up, and it looks for closed trades to give up once after each close, not at every bar. Results are unchanged.
- Changed: with the bar magnifier on, a run that puts the magnifier's bars together from smaller ones asks the calendar once for each stretch of trading hours. It asked for every chart bar and every magnifier bar, several times over. Results are unchanged.
- Changed: a request that reads the bars of the script's own chart, and a native program's declared series, ask the calendar at the edges of a period and no longer at every bar. Values are unchanged.
- Changed: a request with lookahead finds the chart bars of its periods without asking the calendar about each one. Values are unchanged.
- Changed: a request on finer bars whose periods end inside a bar of the chart no longer reads the symbol's hours and the time frame of the finer bars from their texts at every bar. Results are unchanged.
- Changed: a chart whose bars are put together from smaller ones asks the calendar only where one of its bars can end. It asked at every smaller bar. Results are unchanged.
- Changed: a run remembers only the newest bar of each request. 1.16.0 kept a row for every bar that a request had delivered, so the memory of a script with many requests grew with the length of the run, also for a request that a script makes in a function or a loop. Three scripts with many requests on finer bars take 11 to 19 percent less time than on 1.16.0. Values are unchanged.
- Changed: a request that is put together from finer bars than the chart's takes all the bars at once that only join its period. Results are unchanged.
- Changed: when a script moves all its lines, boxes and labels on every bar, the engine no longer reads the records of removed ones that are older than all that still stand. 1.16.0 read each of them every time. One such script takes 0.87 of its time on 1.16.0. Drawings and values are unchanged.
- Changed: `str.match` compiles a pattern once and keeps it for the rest of the run, so a script that searches with the same patterns on every bar takes much less time. A run keeps its last sixteen patterns of up to 128 characters. A longer one, and one with a repeat count such as `{2,4}`, is compiled at each call as before. Results and error texts are unchanged.
- Changed: a run asks its calendar once for a stretch of bars that follow each other without a break, not for every bar. Runs take less time. Results are unchanged.
- Changed for native hosts: the decision context of a callback is read where the run keeps it. The reference is valid during the call only; take a copy to keep it.
- Changed: a script that reads its equity or its net profit no longer goes over all its open lots at every read. Results are unchanged.
- Changed: a script that goes through its closed trades on every bar takes less time. It reads the number of trades, every value of `strategy.closedtrades`, such as the times, the profit and the size, and the names and comments where they lie, without a new text for each read. The same holds for the names of the open trades and for `strategy.position_entry_name`. Results are unchanged.
- Added: for strategies in C++, `LentText` (`pineforge/lent_text.hpp`): a text of a trade that is read where it lies and turns into a `std::string` for whoever keeps it. `PineStrategyHost` hands it out from `closed_trade_entry_id_text` and its like. The getters that hand out a `std::string` stay.
- Changed: a run works out its highest and lowest equity, its drawdown and run-up, its counts of won and lost trades, the best and the worst of an open lot and the points of its curve when a program reads them or the report needs them, not at every bar. Runs take less time. Results are unchanged.
- Changed: a new map no longer writes room for 4,096 pairs, and a changed value in a map is written where it lies. Results are unchanged. A run with a memory area of its own reports less room used.
- Changed: a series and the window of an indicator of up to 1,024 values lie in one block of memory. Values are unchanged. Build strategies anew against this version's headers.
- Changed: indicators that go over their whole window at every bar, such as `ta.wma`, `ta.mfi`, `ta.cci` and `ta.median`, look their values up once for the walk. Values are unchanged.
- Changed: `time()` and `time_close()` with a session keep their answer for as long as it holds instead of asking the calendar on every bar. Values are unchanged.
- Changed: a request on finer bars works out the opening of a chart bar's first bucket once for each bucket and no longer at every chart bar. Results are unchanged.
- Changed: on a symbol with a list of trading days, `request.security` on finer bars asks the calendar only where its answer can change. Such a run takes less time. Values are unchanged.
- Changed: before the run begins, a daily or weekly chart with finer bars asks the calendar once for each session day, not for every finer bar. Results are unchanged.
- Changed: a request for a longer time frame asks the calendar once for each period, with lookahead too, and also on a symbol without a list of trading days. It asked about every finer bar. Values are unchanged.
- Changed: on a daily chart with finer bars beside it, a request for a week or a month asks the calendar once for each daily bar and no longer for every finer bar. Values are unchanged.
- Changed: a request for a day, a week, a month or several days asks the calendar once for each stretch of trading hours also where the run is given the exchange's daily bars, and `time`, `timeframe.change` and `ta.vwap` do so there, too. They asked at every bar. Values are unchanged.
- Changed: a `request.security` whose timeframe the script works out during the run asks the calendar once for each stretch of trading hours, like one with a fixed timeframe. On a chart within the day a script with many such requests mostly takes less time than with 1.16.0; on a chart of days some take longer, up to five times, a fraction of a second over twenty years. This alone changes no value.
- Fixed: with trading hours that name no trading day at all, a bar on a listed holiday searches the calendar up to a week after the last listed day; 1.16.0 searched up to the year 10000 at every such bar. Values are unchanged (#1705).
- Added: A run can supply the chart instrument's own higher-timeframe bars as `own_feeds` in the `--symbol-feeds` index. Requests on the chart's instrument at those timeframes then take the supplied bars instead of the aggregate of the chart's bars, and the report's fingerprint records them.
- Added: a request on the chart's own symbol can have history from before the chart's first bar. Hand in the exchange's own bars from further back for each timeframe that the script requests (`own_feeds`, in C `strategy_set_native_security_feed`), and name their first day as `security_range_start_ms` in `syminfo_metadata` (`docs/pages/mtf.md`). 1.16.0 left such bars out, whatever start date the run named, so a 200-day average on a chart of minutes was `na` until 200 days had passed.
- Added for native hosts: `reprice(handle, price)`, in C `strategy_native_reprice_v1`, gives a live limit or stop another price and nothing else, also behind the entry's fill. In the order of time it then stands where 1.16.0's replace put it, behind every order called before, and it is as young as this call: the next price is the first one that it meets. A trail, a stop-limit and a market order are refused with `InvalidTrigger` and work on; an order that has gone answers `NotWorking`.
- Changed for native hosts: in the event of a fill (`ExecutionAppliedEvent`) `allowance_before` says what was left of the order at its turn. Where a fill of its group had lowered the order at that same price or on that same way of the bar, 1.16.0 still gave the units from before.
- Changed for native hosts: a fill in a `Reduce` group takes its units off every other order of the group, whatever its side, also of one that the same price has reached, as in 1.16.0. An order for everything (`Flatten`) has no units to lose and stays; 1.16.0 ended it.
- Changed for native hosts: an order that waits for its entry joins its group when that entry has filled; 1.16.0 lowered or ended it before. So an entry's own fill never lowers the exit of the lot it opens, while the exits of older lots are lowered by it. When the group takes out the entry itself, the waiting order ends with it, with the reason `OwnerGone`.
- Changed for native hosts: an order at a price that waits for its entry with `NativeArmFirstMatch::AfterArmPrint` (C: `PF_NATIVE_ARM_FIRST_MATCH_AFTER_ARM_PRINT`) waits for the next print also behind a bar's closing calculation. 1.16.0 let it trade there at the very print at which its entry had traded, when that print was the last one of the bar.
- Fixed: The native C API now returns `PF_NATIVE_E_UNSUPPORTED` instead of `PF_NATIVE_E_TAG` for a declared intent sent in a form this version cannot represent. Values outside the enumeration still return `PF_NATIVE_E_TAG`.
- Changed: in a Pine run each bar has one equity point. A bar with a fill uses the equity right after its last fill, at that fill's price; 1.16.0 used the closing price. A bar without a fill is still valued at its close. Paid entry fees are taken off, and an estimated exit fee is not. Monthly returns, Sharpe and Sortino can move with the curve; their formulas are unchanged. A native run still takes one point at each closing calculation, at the bar's close.
- Changed: `strategy.cancel_all` also removes a waiting margin call. If the account is still short when it is checked again, a new call is made.
- Fixed: the size of a margin call in a Pine run. The missing money is no longer rounded. Divided by the declared margin percent it is, to ten significant digits. Where that amount lies at a whole quantity step, a call can be one step larger or smaller before the multiple (#1698). A native run rounds neither, as in 1.16.0.
- 2.0.0, breaking for native hosts: an order that opens a position can no longer wait for another order's fill; it is refused with `InvalidOwner`. Submit it as an ordinary order when the notice of that fill arrives. A close can still wait.
- Changed: a lot that a close opens (when the close sells or buys more than the position it closes) now keeps the close's own order id, `Close entry(s) order strategy.close_<n>` or `Close position order`, in the order actions, the open trade and the open lot. Only the closed trade row and the trade list take the label of the entry or position the close named.
- Changed: with fill calculations on, a script calculates once after the fills at a price, or at the next halt when the price moves on continuously. An order placed after a fill can trade at that same price. Before a gap there is no second round, and the next opening price applies. The chart close supplies the closing calculation. A native program still calculates behind every fill, right after its notice; `NativeCalculationTrigger::EachStopWithFills` (C: `PF_NATIVE_CALC_TRIGGER_EACH_STOP_WITH_FILLS`) gives it the script's way.
- Changed: on a session whose windows are joined by `U`, a requested bar that ends inside the break is complete with the first bar after the break. 1.16.0, where a comma joined such windows, gave it with the last bar before the break.
- Changed for native hosts: where the close of the session or a break cuts a bucket of a declared series within the day short, bars that print behind that close make a bucket of their own, dated by the close; 1.16.0 left them out of the series. The bucket that is cut short comes with the last bar of the hours, as in 1.16.0.
- 2.0.0, breaking: with the hours `1800-1700` the day and every bar count from 18:00, where trading starts, in a script, in a native program and in its declared series. 1.16.0 counted this one text from 17:00: its day opened an hour before the hours did, and its 240-minute bars opened at 17:00, 21:00 and so on. For days from 17:00 give the hours `1700-1700`, also where the first trade comes at 18:00; with `1800-1700A1700` the day still opens at 18:00, and only the bars within it count from 17:00. Daily bars stamped at 17:00 beside `1800-1700` still belong to the day that opens at 18:00, on a chart of their own and beside a chart within the day (`strategy_set_native_security_feed`), so they give the same weeks and months as before. So do daily bars stamped at 18:00. A bar of a declared series is told with its own interval.
- Changed: in a script and in a native program, a bar that would open in the last minute of a trading window is a bar of its own, such as the one of 13:45 on the hours `0845-1346`. 1.16.0 joined it to the bar before. A live run waits for this bar: if your feed has none, the run stops with the first bar of the next session, or does not start when its warmup holds a whole day. Write the minute behind the close as extended hours, `0845-1345E0845-1346`, and it stays with the bar before.
- Fixed for native hosts: two levels that differ in their last digit alone each trade at their own price, the nearer one first; 1.16.0 traded both at the level of the order that was sent first. Two levels on one tick are one level: the order that was sent first trades first, as in 1.16.0.
- Fixed for native hosts: an order that comes into being while a bar's way runs from one corner to the next has its turn at its own level also where another order has just had its turn at that price. That holds for one that the program sends or moves there, in a notice or a calculation, and for one whose entry trades there. 1.16.0 passed it by until the next corner: of two buy stops at 110 sent on the way from 105 to 112 the second traded at 112; now both trade at 110. An order that a fill brings into being is asked with the price at which that order traded, for a limit with `limit_fill_penetration_ticks` with the limit's own level, and sees the way from there on: with a buy limit at 100 and a distance of 3 on the way from 105 to 93, a stop at 98 sells at 98; 1.16.0 sold it at 93. A stop at the very price where such a limit has come far enough trades there, behind the limits that are due; 1.16.0 could pass it by until the next corner. With `AtArmPrint`, the default, this holds as well for an order that the program writes on the way on which its entry then trades, also with `execute_current` and in a run fed with trades. With `QuantizeFillsAndTriggers` the price has to come to the tick of such a level, from either side; the tick on which the order came into being doesn't count. A stop or a limit that the program sends in the notice of a fill at an opening, or in the calculation behind that fill, and whose level that price has already reached, trades there, at that price: behind a purchase at 100 a stop at 100.5 sells at 100. 1.16.0 kept it until the way came to its level or to the next corner.
- Fixed for native hosts: on a day on which the clock is set back or forward, a declared series within the day has the same bars as a run of its width, and every input is in one of them. 1.16.0 counted the whole day by the clock at its noon, so a bucket could be told an hour off and inputs could be left out.
- Fixed for native hosts: in a stream, the bucket of a declared series within the day that a break cuts short comes with the last bar before the break also where the named days leave out the part behind it, as on the Saturday morning of `1900-0745,0830-1320:23456`. 1.16.0 told it with Monday's first bar; its batch runs told it in time.
- Fixed for native hosts: with the hours of a night and a day and no named days, such as `1900-0745,0830-1320`, a stream goes on when Friday's evening or Sunday's is without a bar, be its bars minutes or days; 1.16.0 stopped there with a gap. Without a bar on Sunday's evening, Monday's first bar by day opens the session day as in a run over all bars, the very bar that 1.16.0 refused. A stream still takes the bars of a weekend where the hours name no days, now as bars outside the hours.
- Fixed: a live run that refuses a bar outside the trading hours says so and names that bar, in its warmup, too; 1.16.0 spoke of an in-session gap, though no bar was missing.
- Fixed for native hosts: in a stream on hours that begin at night and end inside a slot, such as `1500-0500,0845-1346` in bars of five minutes, a day of a declared series holds the bar of that last slot and comes with it; 1.16.0 told the day one bar earlier, and that last bar was in no day. Where no bar comes in that slot, the day comes with the first bar of the next one.
- Fixed for native hosts: in a stream with bars behind the close, the next day, week or month of a declared series is told with its own `interval`; 1.16.0 told it with the interval of the one before.
- With a list of trading days (`session_corrections`, `session_holidays`) the list says when a day ends, for every type of symbol and every requested bar, one within a day too: the days that it names end at their listed close, all others at the usual one. Several days, weeks or months, such as `"2D"` or `"3M"`, end with the last trading day of the whole period. A run that is given all of its trading days (`symbol_calendar_days`) follows the same rule up to the last of them. Where the chart's bars stop earlier, the value comes with the first bar of the next trading day. Without a list the type of the symbol says whether an early end completes a requested bar, as in 1.16.0: no for `forex`, `cfd` and `crypto`, yes for every other type. So a US share's half day without a list shows the day's value, and that of the 240-minute bar that opened at 09:30, with its own last bar. In hours without a close between two days, such as `1700-1700`, an early end completes none, whatever the type: the value comes with the chart bar that reaches the end of the requested bar, or with the first one behind it. Once you give a list, name the half days too: one that it leaves out shows both values with the next day's first bar. The new run warning `request_ended_next_day` counts such days for each request and names the first of them. To name a day: `strategy.add_session_correction(20261127, "0930-1300")` in a program, `strategy_add_syminfo_session_correction(s, 20261127, "0930-1300")` in C, `--syminfo session_corrections=20261127=0930-1300` for the live runner, `"session_corrections": [[20261127, "0930-1300"]]` in a syminfo file (#1117, #1581, #1755).
- Fixed: when a run lists days off or special hours, a requested week or month opens with its first trading session, also when no chart bar begins on that day. `time("W")` and `time("M")` give the same opening.
- With windows joined by `U`, a requested bar can open in the break and trade only behind it. With an extended close before the break (`1000-1200E1000-1205U1245-1500`) it ends at that close, together with the bar before it. In a batch run without lookahead the chart bar that reaches this end shows the later of the two, with all of its trades; a stream shows it after the break, when these trades have arrived.
- Changed: an order called again with the same id in one calculation keeps the queue place of its first call only while its price and its size stay the same. A market order that gets its first limit or stop goes to the back of the queue. On live input, a price that does not open a bar is matched in a Pine run as one move from the last price, and each fill keeps its own booked price.
- Added for native hosts: the notice of a margin call tells more. `native_order::MarginCallEvent` also has `id`, the call's numbered name (also where the run gives its calls a label of its own), `bar_time_ms`, the opening of the bar in which it traded, `fill_price`, the same price as `mark`, and `ticket`, the order's key. In C, `pf_native_margin_call_v1` has `number`, `bar_time_ms` and `ticket` at its end, and a caller that hands over the old `struct_size` gets the old fields.
- 2.0.0, breaking for native hosts: `NativeStrategyHost::resolve_margin_call_units` is removed. The order machine sizes every margin call from the account's shortfall at the run's margin rate; a host can no longer change the units. Its view type `NativeMarginCallView` is removed with it, so an old override fails to compile.
- 2.0.0, breaking for native hosts: `NativeStrategyHost::resolve_margin_requirement` is removed. The order machine computes the margin requirement from the run's margin rate for the position's side, and compares it with the account's equity, open-lot commissions included. `NativeMarginRequirementView` and `NativeMarginDecision` are removed with it, so an old override fails to compile.
- 2.0.0, breaking for native hosts: `NativeStrategyHost::margin_check_allowed` is removed. The account looks at an opening, at every corner of a bar's way, behind every fill and at the close; a host can no longer skip a check point. `NativeMarginCheckPoint` and `NativeMarginCheckKind` are removed with it, so an old override fails to compile.
- 2.0.0, breaking for C++ code that calls `native_order::WorkingRequestCore` itself: the class is the engine's own now, and its functions that nothing else used are removed. The `prepare_...` and `install_...` pairs for commands, fills and triggers are gone; each has one `apply_...` form. `TargetObservation` is gone, and with it `opening_observation_count`, `opening_observation_at`, `apply_evaluation`, `refresh_allowance` and `refresh_cohort_allowance`: `apply_book_binding` binds a close to the position that it meets. Hosts keep sending orders through `NativeStrategyHost`. Gone with them are `apply_bound_expiry`, `PreparedSubmit`, `PreparedReplace`, `PreparedCancel`, `PreparedExecution`, `PreparedMutation`, `MutationPlan`, `ReceiptLookup`, `ArmContext`, `InstalledCommand`, `InlineCommandEvents`, `HandleVisitor`, `AnchoredLevelResolver` and the fields `CommandContext::units_are_scope_boundary`, `ExecutionProposal::pre_target`, `ExecutionProposal::pre_fill` and `CommittedExecutionFacts::post_target`.
- Changed for C++ code that drives a `native_order::WorkingRequestCore` itself: `ExecutionProposal::request_left` says how many whole steps of the request are left behind this fill. With a number above zero the request goes on; without one it ends with the fill.
- New C++ fields: `Trade::exit_intent` (how the close was asked for: a transaction, a close of one entry or a close of the position), `Trade::cumulative_pnl` (closed profit up to this row), `closes_before_entry` in `Trade` and `PyramidEntry` (how many trades were closed when the lot entered), and `PyramidEntry::entry_commission_paid` with `entry_commission_count` (the fee its opening paid, and the units it was paid for). Rebuild every C++ module and native host. C programs don't see these fields.
- `TradeLedger::kRecordBytes` is 216 and `kLedgerEntryBytes` is 360 on 64-bit hosts. Ledger records are process-private scratch.
- Changed: in Pine, the highest profit and deepest loss of a trade in percent use the exchange rate at each price, include the opening fee, and keep the largest percentage. 1.16.0 divided by a cost that was not converted.
- `Trade` and `PyramidEntry` still accept their 1.16.0 brace initializers. Rebuild C++ hosts for the appended order fields. The engine counts text it retains, excluding copies held by callers.
- Numeric series and indicators can move long histories to shared temporary storage without shortening the lookback. The header computes the default size of these windows; `CacheDefaults::ta_history_pages` changes it.
- When many runs share one machine, make the memory windows in `CacheDefaults` smaller before each run. Every run has windows of its own. Smaller ones read the disk more often and leave the results as they are.
- Rebuild C++ indicators with the new window layouts. Long histories and indicator work arrays can use scratch without shortening the lookback.
- Rebuild C++ callers for the new matrix and drawing checkpoint storage. `ScriptCacheScope` sets shared script cache sizes and reports pins and dense workspace estimates through `peak_charged_bytes()`; string, map and matrix visitors can stream results alongside the existing owning APIs.
- C++ callers: `DrawingArena::at()` and `pf_require_live()` now return a holder for drawing records. Use `*` or `->` and keep the holder as long as you need the record. Strategies made by the converter need no edit.
- Changed: copying a deleted line, box or label, deleted by the script or by the limit, gives a new drawing with its former content; 1.16.0 gave `na`.
- Changed: a label made from a `chart.point` with only a time and no `xloc` has `na` as its x; 1.16.0 switched to bar time. Give `xloc = xloc.bar_time` to keep the time.
- Changed: in C++, a `DrawingArena` with a limit of 0 keeps up to five drawings, and creating a sixth deletes those five; 1.16.0 read the limit as 1 and kept only the newest.
- Changed: in C++, a `DrawingArena` writes its drawings to a temporary file once it has made six more than its limit, which is 50 if you give none; 1.16.0 kept them in memory. Outside a run, each look at a drawing then reads that file. An arena made with `StandingDrawings{}` stays in memory as long as there is room, but it can't copy a drawing that is deleted.
- Changed: `max_lines_count`, `max_labels_count` and `max_boxes_count` let up to five more drawings stay than they name; the next one then deletes the oldest six. 1.16.0 kept exactly the number.
- Fixed: a `linefill` goes when one of its two lines goes, deleted by the script or taken by the limit on lines; `na()` of it is then true and `linefill.all` no longer holds it. In 1.16.0 it stayed. Scripts converted anew ask for this; a C++ program that has both arenas calls `pf_linefills_follow(fills, lines)` whenever lines have gone.
- Rebuild C++ graph users for native handle pins. Nested `ElementSerialization<T>` fields and shared elements can use one spilling graph across histories and collections.
- C++ hosts can specialize `ElementSerialization<T>` before using `Series<T>` to spill opaque values; without a specialization the host still owns the memory bound.
- Rebuild C++ callers that use `CacheDefaults`: its layout is new. The order pools have byte allowances of their own.
- A borrowed closed trade row is valid until the next ledger read. `CacheDefaults::materialized_cache_bytes` defaults to 64 KiB.
- C closed trade strings remain readable across subsequent queries until the next run or handle destruction. Hosts can project ledger text with `set_text_projection`.
- 2.0.0, breaking for C++ hosts: `stream_order_action_at` returns the action by value and `output_event_at` returns an optional event by value. The engine no longer keeps a copy for each row that was read. Store the returned value instead of a reference or pointer, and check the optional before use. The C functions are unchanged.
- Changed for C++ hosts: where a native order that a program built on `PineStrategyHost` sends itself and an order of its script have the same price, the one sent first trades first, also on the way through a bar. There 1.16.0 gave the script's order its turn half a tick early. The program's order may also open a position, which 1.16.0 refused at its turn. If the program cancels one price of a script's exit with two prices, the other goes with it; 1.16.0 left it working. An entry that the script calls behind a close opens its own units also where the program has closed the whole position in the meantime; 1.16.0 dropped it there, except with `close_entries_rule = "ANY"`.
- Changed for C++ hosts: in a run fed with single trades, a native limit that a program built on `PineStrategyHost` sends beside its script pays its own price where an earlier trade has fallen short of it and a later one jumps over it, as in a native run; 1.16.0 paid the later price.
- Changed for C++ hosts: a native stop that a program built on `PineStrategyHost` sends behind an entry of its script with `NativeArmFirstMatch::AfterArmPrint` waits for its own level also where that entry trades at the high or low at which the bar turns, as in a native run; 1.16.0 let it trade at the entry's price there.
- Changed for C++ hosts: beside an open trade with a size below zero (see `strategy.risk.max_position_size`), a native order that a program built on `PineStrategyHost` sends goes by the position, as the script's own orders do. A close takes no more than the position holds, and nothing where the position is zero or on the other side than the trades it is meant for. Where such a trade has turned the position, a flatten trades back to zero and opens a trade for that, as `strategy.close_all` does. 1.16.0 had no trades below zero.
- Changed for C++ hosts: a program built on `PineStrategyHost` hears of each fill of its script before the script's next order trades, at an opening and with orders on the close (`process_orders_on_close`); `on_native_print_end` comes behind all fills of a price. 1.16.0 traded two orders together in two forms and told of both afterwards, so the program read a position that it hadn't heard of: at the close an entry and its own exit, at an opening a close and an entry called behind it. Beside a script, an order that waits for an entry of the script trades behind all of the script's orders that the same price finds. 1.16.0 traded it ahead of them in two cases: at an opening, ahead of that entry's own exit, and with orders on the close, ahead of a close by name (`strategy.close`). So such a program can close other units than before, or none.
- Changed for C++ hosts: an order that a program built on `PineStrategyHost` trades beside its script, such as one that it sends when it hears of a fill, counts for the script's orders that still wait, as if it had come before their calls. An exit takes no more than is left of its lot, a close by name keeps the units of its call and takes at most what was held when the program's order traded; 1.16.0 could also sell a unit of an entry that was still waiting then. `strategy.close_all` takes all that was held.
- Changed for C++ hosts: when an order of the program's own trades between a script's calls and their turn, the script's waiting orders go by the position that it leaves, as if it had come before the calls; only an entry that `pyramiding` refused at its call stays refused, as in 1.16.0. An entry closes what is still held against it and opens its own size. In 1.16.0, with `process_orders_on_close` or `calc_on_order_fills`, one that waited at a price kept the units that it was to close: a call to sell 1 beside 3 long opened 4 short once the program had closed the 3.
- Changed for C++ hosts: a market order that a program built on `PineStrategyHost` sends through the script's functions in the notice of a fill trades at that price, or at the bar's next price if the fill came between two of the bar's four prices. 1.16.0 waited for the next opening.
- Changed for C++ hosts built on `PineStrategyHost`: a result that the program books itself with `record_close_trade` also counts for the script's limit on losing days, `strategy.risk.max_cons_loss_days`; 1.16.0 counted filled orders alone there.
- Changed for C++ hosts: in a program built on `PineStrategyHost`, `native_working_requests()` lists an exit of the script from the calculation on in which the script calls it; 1.16.0 listed it only later. A trail that such a program sends for a number of units while nothing is held ends with a `NoEffectEvent`, as in a native run; 1.16.0 refused it at its turn with a `MatchRejectedEvent`. No trade differs.
- Changed: in a Pine run, a size reads as its count of 0.00000001 units times 0.00000001: a position of 1.0089 units reads 1.0089000000000001. So `strategy.position_size`, the answer of `strategy.default_entry_qty` and the sizes of `strategy.opentrades` and `strategy.closedtrades` can differ from 1.16.0 in the last digits, and the average price, the open profit and the largest position with them. In a position of more than about 11 million units they can also differ from the list of trades, which keeps the sizes as booked. With a default size above 22,517,998 units, an order that is given the answer of `strategy.default_entry_qty` can come out one step smaller; an order without a size of its own doesn't. Compare sizes with a small tolerance, not with `==`.
- Native hosts can share run inputs, stream journal fields, events, live requests and profits, and supply opening IDs without constructing a handle vector. Rebuild C++ hosts for the new `NativeWindows` fields.
- `CacheDefaults::NativeWindows` adds `feed_cache_bytes`, `event_payload_bytes`, `tick_chunk_bytes`, `snapshot_window_bytes`, `output_chunk_bytes`, `request_window_bytes`, `feed_window_bytes`, `site_window_bytes`, `delivery_window_bytes` and `calendar_window_bytes`.
- `OrderKeyCodec` opts toolkit keys into the order scratch budget and supports host-owned `SessionKey` text. See [memory management](docs/pages/memory-management.md) for lifetimes.
- C++ hosts can set `CacheDefaults::LinkWindows` before a run and visit pending orders and matching origin positions without collecting vectors.
- Rebuild C++ hosts for owning-text accounting on lots, trades and failure arguments. Report columns, borrowed action and event views, and admission and diagnostic readers now support [memory windows](docs/pages/memory-management.md). Live borrows can exceed their targets without losing data.
- Recorded series now count toward the shared cache total until replacement or host destruction. C++ hosts can include private reader storage with `set_recorded_series_reader_with_bytes`.
- Rebuild C++ hosts for the new request and calendar windows. Use `CacheDefaults::NativeWindows` before setup, `configure_native_fx_pairs` for parallel FX arrays, and `runtime_children` to iterate subdivisions without an owning result.
- Changed: in a live run by single trades, a script gets no bar for an interval without a trade: no calculation, no margin check and no fill. A bar opens with its first trade, and `bar_index` and lengths in bars count accordingly. 1.16.0 calculated such quiet intervals as bars with zero volume. `strategy_stream_advance_time` and `stream_advance_time()` only close the forming bar, once the clock is at or past its end; a supplied bar with zero volume is still a bar. In a native run a quiet interval within trading hours stays a bar at the last price with zero volume; `NativeRunSpec::quiet_interval_bars` set to false leaves it out (in C the field of that name, with `PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS`). On a day off that the run lists, and behind an early close, there is no such bar.
- Fixed: `scripts/run_strategy.py` now leaves a position still open at the end of a graded range out of the trade list when the reference list was cut from a run that went past the range (`trimmed-chart-window`), and writes it when the reference run stopped at the range's end (`computation-chart-window`); before, it did the opposite.
- Changed: A pending close now shows its own order id. The closed trade still names the entry or position it closed.
- 2.0.0, breaking for webhook alerts: the id a webhook alert carries for a close (the payload field `order.id`) is now the close order's own name, the name the order list shows, instead of the 1.16.0 label. Update any alert receiver that matches on the old value. A rule with `"match": {"order_id": ...}` in a `--webhook-routes` file matches on the same name, so update it too: a rule with an old name no longer matches, and the close goes on to the next rules and the default target.

  | Close | `order.id` in 1.16.0 | `order.id` in 2.0.0 |
  |---|---|---|
  | Close of the entry `L`, whole or partial (`strategy.close("L")`, `strategy.close("L", qty_percent = 50)`) | `__close__L` | `Close entry(s) order strategy.close_<k>`, where `<k>` is the place of that close call in the script, counted from 0 |
  | Close without the name of an entry (`strategy.close("")`) | `__pine_close_all` | `Close entry(s) order strategy.close_<k>`, counted the same way |
  | Close of the whole position (`strategy.close_all()`) | `__pine_close_all` | `Close position order` |
  | Margin call | `__margin_call__` | `Margin call <n>`, numbered from 0 |
  | Limit `strategy.risk.max_drawdown` | empty | `Close Position (Max Drawdown)` |
  | Limit `strategy.risk.max_intraday_loss` | empty | `Close Position (Max intraday Loss)` |
  | Limit `strategy.risk.max_intraday_filled_orders` | empty | `Close Position (Max number of filled orders in one day)` |
  | Limit `strategy.risk.max_cons_loss_days` | no alert, the position stayed open | `Close Position (Max consecutive loss days)` |

  An order from `strategy.entry`, `strategy.exit` or `strategy.order` keeps the id the script gave it, also when it closes a position. `strategy.risk.max_position_size` cuts an entry and closes nothing. Where the script gives no comment, `order.comment` was empty in 1.16.0; it now carries the text the trade list shows: the order's id or, for a close, `Close entry(s) order L` or `Close position order`.

  A closed trade's exit id says what was closed, not which order closed it. It has the names of the next entry, also where a script reads it (`strategy.closedtrades.exit_id`). For a close of the entry `L` a script read `Close entry(s) order L` in 1.16.0 already.
- 2.0.0, breaking for C readers of closed trades: in a Pine program, `strategy_closed_trade_exit_id` now returns the exit name that the trade list shows, where 1.16.0 returned the engine's own id. The trade rows of the report, the live runner's `--trade-text` file and `scripts/run_strategy.py` carry the same names. Update any reader that compares with an old value or strips the `__close__` prefix. An exit from `strategy.exit` keeps the id the script gave it.

  | Close | Exit id in 1.16.0 | Exit id in 2.0.0 |
  |---|---|---|
  | Close of the entry `L` (`strategy.close("L")`) | `__close__L` | `Close entry(s) order L` |
  | Close of the whole position (`strategy.close_all()`) or a close with an empty target | `__pine_close_all`, or `__close__` where a C++ host called `strategy_close_all()` itself | `Close position order` |
  | Margin call | `__margin_call__` | `Close position order`, with the exit comment `Margin call` |

  A risk-limit close now shows its reason as the exit ID, for example `Close Position (Max Drawdown)` or `Close Position (Max number of filled orders in one day)`; in 1.x the drawdown, intraday-loss and filled-order limits returned an empty exit ID. Where the script gives no comment, `strategy_closed_trade_exit_comment` returned an empty text in 1.16.0 and now returns the exit ID.
- Changed: in the pending order view, `qty` is the quantity at work, and an exit that waits for its entry shows the quantity asked for. Exit prices with different quantities get a row each. `tv_carry_qty` holds the position at the call, also while the calculation that sends the order is running. `market_admission_observation_requested_quantity` keeps the quantity asked for, before any cut.
- A request of another symbol written as a bare ticker now reads that ticker's pro_name listing: the installed key whose new `pro_name` fact (`strategy_set_symbol_facts(s, key, "pro_name", id)`) is the key itself. syminfo keeps the spelling as written, and the exact installed key still comes first. Two such keys of one ticker refuse the request at its site (`symbol_feeds_refused`, reason `pro_name_listing_duplicate`); installing both is allowed. Write the exchange in front of the ticker in the request then. The chart's own pro_name is set with `strategy_set_syminfo_string(s, "pro_name", id)`, and generated code asks `chart_reads_bare_ticker()` under `PINEFORGE_HAS_SYMBOL_PRO_NAME_V1`. The docker harness installs `pro_name` from each listing's and the chart's syminfo object. A host that sets no `pro_name` runs and hashes as before.
- Changed: report syminfo records `tickerid` and `pro_name` when supplied.
- Fixed: a `--syminfo` file with a `tickerid` and no `ticker` gives a script what stands behind the colon in `syminfo.ticker`, in `run_json.py` and in `pineforge-run`; 1.16.0 left it at `UNKNOWN`. A `ticker` in the file or from the runner counts over it.
- Changed: `BacktestEngine` gains one virtual, `set_host_symbol_string`; `source::PineStrategyHost` and `source::SymbolFacts` each grow by a `pro_name` string. Rebuild native hosts and strategy modules against the 2.0.0 headers. The live engine layout stamp is listed in the 2.0.0 stamp entry below.
- Fixed: a request of another symbol finds its data in any letter case, with an exchange prefix or without one; in 1.16.0 every letter had to fit. `syminfo` keeps the spelling as written. Installing a key that differs from an installed listing only in letter case is refused (`symbol_feeds_refused`, reason `listing_case_duplicate`). Install the listing once; a request finds it in any letter case.
- Fixed: `syminfo.ticker` of a requested symbol is what stands behind the first colon of its symbol, also when the ID carries data settings such as extended hours. 1.16.0 gave what stood behind the last colon of the whole text, `C` for `A:B:C`. So a bare `C` no longer names an installed listing `A:B:C`; write the whole name. The live runner gives its chart the ticker by the same rule.
- Added for C++ callers: the header `pineforge/source/pine_ticker_id.hpp` takes a ticker ID apart (symbol, prefix, ticker) and puts one together. The engine, the live runner and the generated programs use it.
- Added: the run parameter `max_unfilled_orders` (`NativeRunSpec::max_unfilled_orders`, default 100000) caps the orders open in the book that have not filled any part. Placing one more stops the run with the new failure code `max_unfilled_orders_exceeded`, which names the count and the limit. Runs below the cap are unchanged.
- `max_unfilled_orders` covers native orders and Pine orders alike. Set it in `NativeRunSpec`, in the C run spec with the mask bit `PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS`, or for a Pine run in `StrategyOverrides::max_unfilled_orders`. With a limit of one, the second waiting buy stops the run.
- `max_unfilled_orders` also counts each exit instruction while it stands, with or without units, so a script that makes a new exit name on every bar stops at the limit. The same name for two entries counts twice; an exit called again under its name and entry replaces itself.
- Fixed: in a live run, a request for several days (2D, 3D) showed its bar as finished at the end of each day. It is finished when the last trading date of the group closes, as in a backtest.
- Fixed: with a supplied calendar, a live run no longer closes a requested day, week or month before its last bar where the chart's bars don't fill the day evenly, or where a chart bar is made of finer ones. A period also stays open at the end of the bars when they stop before its close.
- Fixed: when a live run on trades ends (`stream_end`), a trade at the very close is now part of the chart's last bar, and a last bar of a day, a week or a month, gathered from trades or from daily input, is calculated when the run was told that its trading is over. 1.16.0 lost the one and left out the other.
- Fixed: in a live run on a chart longer than its input, a bar that the close, a break or a listed short day cuts short, such as the last hour of `0930-1600` or a whole day, is calculated as soon as its trading is over: behind its own last input, or with `stream_advance_time` at the close. 1.16.0 calculated it with the next day's first input, so the orders that it sends were known only then. Their fills stay the same, and so does a run over all bars at once (#1795).
- Fixed: a request for several days on a symbol whose session opens after noon could end one day early when the next group's first date had no bar.
- Fixed: where the run's session calendar or a served daily feed holds a bar, `session.isfirstbar` now restarts on the first bar of that bar's trading day, the day `time_tradingday` names, and so do the default `ta.vwap` anchor and `timeframe.change("D")`; 1.16.0 already restarted those two on the evening bar when the session text opens the evening before, followed a served daily feed, and used the calendar for night-first sessions, while `session.isfirstbar` read only the session text. Bars that no day on file holds keep the day their session text gives. One day on file can hold two sessions with a break between them, for example a holiday with trading and the day after it: each has its own `session.isfirstbar`, as in 1.16.0.
- Fixed: an opposite `strategy.entry` followed by `strategy.close_all()` in one calculation now turns the position; 1.x ended flat.
- Changed: when the caller gives no bar magnifier setting, the engine now follows the script's `use_bar_magnifier` declaration; in 1.16.0 the default was off. A setting that is given still decides: 0 or `false` is off, 1 or `true` is on. In the container, an unset or empty `PINEFORGE_BAR_MAGNIFIER` is no setting. A live stream runs such a script without the bar magnifier, as 1.16.0 did, and says so in its warnings. The bar magnifier works on history only. The bars given at the stream's start run without it, so trades in them can differ from a backtest of the same script; live prices are not affected. (#1680)
- Added: a negative `bar_magnifier` in `run_backtest_full` means that the caller gives no setting; `PINEFORGE_HAS_BAR_MAGNIFIER_NOT_GIVEN_V1` announces it. Regenerate your strategies for 2.0.0: code from an earlier generator reads any number but 0 as on, and it loses a 0 when no timeframe is given.
- Changed for C++ callers: both `run(...)` overloads with timeframes take the bar magnifier switch as `int`, and the default -1 means that no setting is given. Rebuild callers against the 2.0.0 headers.
- C++ files written by 1.16.0's converter still compile, except those with `math.random`. Convert them anew: closes then show their right numbers, a `strategy.risk` limit with a fixed value holds from the first bar, and `math.round_to_mintick` and the history of the strategy's figures come out right. An old file keeps the last digit that `math.round_to_mintick` had in 1.16.0, and in its history `strategy.position_avg_price[1]` and most other figures are 0, while `strategy.opentrades[1]` is 1 for any number of open trades.
- Changed: in the report of a Pine run, each equity rise is divided by its ending high; one that ends at or below zero has no percentage. The report keeps the largest percentage reached. Drawdown percentages are zero when their base is at or below zero; 1.16.0 gave no value.
- Changed: the largest run-up and drawdown percentages in the report of a Pine run are now each the largest percentage reached; 1.16.0 converted the largest money amount, as a native run and `pineforge::metrics::compute_equity_stats` still do.
- Added: runs can start with zero capital. The report then leaves the net, gross and buy and hold percentages empty, while a script reads 0 for its gross loss percentage. With a zero margin rate on its side, an order can trade at full size even when the equity is zero or negative, so it can close or turn a position. A native run has to ask for it with `NativeRunSpec::allow_zero_capital` (in C the bit `PF_NATIVE_SPEC_OPTIONAL_ZERO_CAPITAL` of `optional_mask`); without that it is still refused.
- Daily and weekly requests reuse session dates and closing times. Output is unchanged.
- Lower timeframe requests use less memory for consecutive input bars. Output is unchanged. (#1565)
- The bar magnifier now follows hourly prices between each day's own open and close, using the daily bar's path only on days without finer prices. A Pine run walks each finer bar by its open, high, low and close and, without any, the chart bar itself, so `magnifier_samples`, its distribution and `strategy_set_magnifier_volume_weighted` have no effect there any more; supply finer bars for more detail. Without them the report's `magnifier_sub_bars_total` and `magnifier_sample_ticks_total` are 0. (#1605)
- 2.0.0, breaking C report change: in a Pine run `net_profit` deducts open entry fees, and `gross_loss`, `avg_loss` and `commission_paid` include them. `num_trades`, wins, losses, `best_trade`, `worst_trade` and the `avg_trade` denominator count closed trades only. So do `total_trades`, `wins`, `losses`, `win_rate_pct`, `net_pnl`, `avg_trade`, `best_trade` and `worst_trade` in the summary of the container's report; 1.16.0 counted the lots still open at the end there as well. A position still open at the end stays in the trade list, marked at the last close; its open profit is not in net profit. The JSON summary of `scripts/run_strategy.py` counts every returned row, the open one included. A native run keeps the totals of 1.16.0, in the summary of the container's report too; with `NativeRunSpec::report_entry_fee_when_paid` it deducts the fee of an open entry too. ABI 9 introduced `pf_trade_t::entry_commission` and `pf_report_sink_summary_v1::open_count`. With `--report-replay` or `--report-replay-sink` each point has a new last field, `open_fee_sum`: the entry fees that the open lots have paid, where they count among the losses. The equity of such a point is added up in another order; the [replay page](docs/pages/report-replay-rq.md) gives it. A file without the field is read as zero.
- Changed: with `--report-replay` every closed row has its own `settlement_index` and `recut: null`, also where one exit closes several lots. 1.16.0 booked a closed lot whole and divided it among the rows afterwards, so such rows shared an index and carried the whole lot in `recut`. The quantity, fees and profit of the rows of a lot add up to those `whole_` values. Files of 1.16.0 stay readable.
- 2.0.0, breaking for container users: `docker/entrypoint.sh` runs the compiled strategy with the C++ runner `pineforge-run` instead of `python3 run_json.py`, with the same options from the same environment variables. An option the runner refuses ends with the failure code `run_request_invalid`; the runner exits 2 and the entrypoint 4, as before (`docs/pages/run-failure-codes.md`). The old `run_json.py: error:` text is gone, so a caller that matched it must match the code.
- Added: `pineforge-run`, the C++ program that the container uses, runs a compiled strategy on a price file and writes the JSON report without Python. CMake builds it on Linux and macOS; `PINEFORGE_BUILD_BATCH_RUNNER=OFF` leaves it out.
- Added: a release now carries the library ready built for Macs with Apple silicon on macOS 26 or newer, `pineforge-vX.Y.Z-macos-arm64.tar.gz`. With it a strategy runs on a Mac without Docker; [this page](docs/pages/mac-without-docker.md) shows the way. Releases 1.8.0 to 1.16.0 have no file for Macs.
- Added: a release now carries the live runner ready built for Linux on x86_64 and arm64, `pineforge-live-vX.Y.Z-linux-x86_64.tar.gz` and `pineforge-live-vX.Y.Z-linux-aarch64.tar.gz`, together with `pineforge-feed`, which fetches an exchange's public prices. The two programs need no compiler; [the runner's guide](runner/README.md#ready-programs) shows how to start them.
- Added: `pineforge-run --trade-text PATH` writes the entry ID, the exit ID and both comments of every trade to a file, in the form of the file that `pineforge-live run --trade-text` writes. The report stays the same. It can't be combined with a report sink, a report channel or `--metrics-only`.
- 2.0.0, breaking: give each option of `docker/run_json.py`, `scripts/run_strategy.py` and the other corpus scripts by its full name. 1.16.0 also took the start of a name when only one option began with it, such as `--warm` for `--warmup`; that is refused now, with a line that names the word.
- 2.0.0, breaking: `--tv-compat` and `PINEFORGE_TV_COMPAT` are gone, and giving either is refused. They set three limits at once in 1.16.0; give those you want: `--max-symbol-feeds 256`, `--max-inventory-bytes 8388608` and `--limit-ta-lookback 15000`, or in the container `PINEFORGE_MAX_SYMBOL_FEEDS=256`, `PINEFORGE_MAX_INVENTORY_BYTES=8388608` and `PINEFORGE_LIMIT_TA_LOOKBACK=15000`.
- 2.0.0, breaking: `pineforge-live` no longer reads `PINEFORGE_LIVE_TEST_SPOOL_FILE_LIMIT`. In 1.16.0 the variable limited each file that the cumulative `--report-jsonl` lines are written from to that many bytes; it was there for a test. Nothing takes its place, and the system's limit for the size of one file (`ulimit -f`) counts as before.
- 2.0.0, breaking: `docker/run_json.py` and `docker/pineforge_report_supervise.py` no longer take `--test-only-host-attestation-fd`, which served the tests of this repository. Without it 1.16.0 refused every run of the supervised report channel, and so does 2.0.0, because no host can attest its isolation yet. The list `forbidden_flags` in the manifest of a build without a run has eleven names instead of twelve.
- 2.0.0, breaking for callers of `run_json.py`: the option `--report-mode` is gone with all three values, and `pineforge-run` doesn't take it either. Leave out `--report-mode FULL`: a run without the option gives the same report. `SUMMARY_ONLY` and `STREAMED` were always refused; use `--metrics-only` for the figures without the lists, or `--report-sink PATH` for the lists in a file. A command that still gives the option ends with `run_request_invalid` and exit code 2.
- 2.0.0, breaking: `docker/run_json.py` no longer knows `--metrics-only legacy`: give `--metrics-only`, the numbers are the same. `pineforge-live` calls `--parser` and `--parser-config` unknown options now; 1.16.0 refused them already. The [public contract](docs/pages/public-contract.md) lists every option that is gone.
- Trade rows from `scripts/run_strategy.py`, the release run and the report of `pineforge-live` now carry `entry_commission`, the share of the entry fee each trade paid.
- Changed: in the report of a Pine run, a trade still open at the end shows only the entry fee it paid as its commission; its profit and return still allow for an estimated exit fee. 1.16.0 also counted the estimated exit fee in the commission, as the report of a native run still does.
- Changed: a closed trade's return percent now includes the entry fee in its base: the entry value in account currency plus the entry fee. The Pine functions, the trade list, native programs and the average and largest percentages built on it all take this base.
- Fixed: `strategy.opentrades.profit()` and `strategy.opentrades.profit_percent()` now also take off the fee of closing that trade at the current price. 1.16.0 took off the entry fee alone, so a script that closes a trade once it is in profit could close it too early. `strategy.openprofit` still has no fee inside, and the open lots of native programs show the same numbers as before (#1759).
- Fixed: `strategy.opentrades.max_runup()` and `strategy.opentrades.max_drawdown()` now count the trade's entry fee, as those of a closed trade did already. 1.16.0 left it out, so with a fee an open trade showed too much run-up and too little drawdown.
- Changed: `pf_report_sink_summary_v1` now requires version 1 and all 72 bytes, including `open_count`; any other size (including 64 bytes) or version returns `-1` and writes nothing. A `pf_native_request_v1` capacity other than `PF_NATIVE_CAPACITY_IMMEDIATE` returns `PF_NATIVE_E_TAG` (`-3`).

  The C `struct_size` rule: a struct the caller sizes is accepted at its full `sizeof`, or at a shorter size its header names (the `*_SIZE` constants of `pf_native_request_v1`, `pf_native_run_spec_ext_v1`, `pf_native_working_v1` and `pf_native_callbacks_v1`, and for `pf_native_run_spec_v1` the offset of `limit_fill_penetration_ticks` or `country`). Any other size gets the call's size error: `-1` from the report, observer, selected-window, cache, scratch and FX-curve calls and from `strategy_configure_native_v1`, `PF_NATIVE_E_STRUCT` (`-2`) from the other native calls, and `NULL` with `errno = EPROTO` from `strategy_native_host_create_v1`. An observer that changes the size of `pf_execution_boundary_v1` or `pf_boundary_receipt_v1` fails the run with `PF_NATIVE_FAILURE_CONTRACT`. The engine sets the size of every record it writes or hands to a callback.
- Added: `strategy_set_trade_totals_fd_v1` writes one 16-byte record for each trade of the report into a file of the caller: the profit of the trades up to that row, less the entry fees still open then, and how many rows were closed when that trade opened.
- `strategy.cancel("Close position order")` now cancels a pending `strategy.close_all()` order.
- In a Pine run, maximum equity run-up and drawdown now count each lot at its booked price with charges paid and each account look, including trail starts and the look after the closing calculation; at a price of exactly 0 they count nothing of what is open. A native run still takes them at each closing calculation, or at every look with `NativeRunSpec::report_every_look`. In C this setting and `report_entry_fee_when_paid` are the bits `PF_NATIVE_REPORT_EVERY_LOOK` and `PF_NATIVE_REPORT_ENTRY_FEE_WHEN_PAID` of `report_options`, with `PF_NATIVE_SPEC_EXT_REPORT_OPTIONS`.
- Changed: a margin call closes a trade with exit ID `Close position order` and comment `Margin call` in a Pine program; the C interface returns that ID instead of `__margin_call__`. The filled order is named `Margin call 0`, `Margin call 1` and so on, and a native program's trade carries that name too, with the comment `Margin call`; 1.16.0 wrote `__kernel_liquidation__` and `Margin liquidation`. A native program that names the call itself, by `liquidation_label` and `liquidation_comment` or in C by `margin_liquidation_label` and `margin_liquidation_comment`, keeps its own names, as in 1.16.0.
- When a `strategy.risk` limit closes a position, `strategy.closedtrades.exit_id` and the C closed-trade exit id read the limit's text, the same text as the comment.
- Fixed: hours without a close on any of the seven days count like `24x7`, however they are written, for example `0000-0000:1234567`. `time()` with a negative `timeframe_bars_back` then finds a bar that is missing at the edge of a day, and a range of the run that such a calendar can't carry is refused in the same words. 1.16.0 did so for `24x7` only.
- Changed: a run over a chosen range (`--report-policy selected-window/v1`) works on every chart timeframe, with every request, every input timeframe, every time zone, any number of warm-up bars (`--preroll-bars`) and a binary chart (`--ohlcv-bin`), and makes the trades of a run without a range over the same bars. 1.16.0 took charts of 1, 3, 5, 15, 30, 60, 120 and 240 minutes only, text files only, at most 5,000 warm-up bars, no market whose zone was spelled another way than the chart's, and only scripts that request one minute or one day. `--request-feed-inventory` is still accepted and no longer read.
- Changed: such a range may start and end inside a chart bar, and the rows handed in may begin inside one; 1.16.0 refused all three with `window_boundary_unaligned`, which no run gives any more. The range begins with the next whole bar, and the cut bar is the last of the `--preroll-bars`; without a warm-up it is not run. The last bar of the range is the one that opens last before its end, and it is whole, so hand in its rows up to its own end. A row that opens a later bar is refused with `window_feed_range_invalid`, as before.
- Changed: in the report of such a run `report_window.calendar.timezone` names the market's zone; 1.16.0 named the chart's. `--capabilities-json` gives `selected_window_bars_bin_version` 1 where a range takes a binary chart.
- Added: the C function `pf_plan_selected_primary_with_days_v1` plans a range as `pf_plan_selected_primary_v1` does, and knows the market's days: days off, the hours of single dates and the list of trading days. It also plans a chart of several days, such as `2D`, that is made from other bars.
- Changed: `pf_plan_selected_primary_v1` takes an end inside a chart bar, and the last bar is whole; 1.16.0 refused it with status 3. The same holds for a start and a fed start. A program that read the chart's openings from that refusal finds them in the same fields at status 0: `bound` is 1 when no chart bar opens at the end, 2 when none opens at the fed start, and -1 when both are openings. `value_ms` is that time, `previous_boundary_ms` and `next_boundary_ms` are the openings before and behind it.
- `ta.sma` and `math.sum` stay `na` after their running total overflows, even when the length changes. This also applies to simple-average seeds for RMA and EMA.
- Requests for another symbol now read its supplied `syminfo.pointvalue`, or `na` if omitted.
- Added: the chart's `session_kind`, `regular` (default) or `extended`, is what `syminfo.session` reads, and `session` holds the hours.
- 2.0.0, breaking for native hosts: the script layer's own tables of orders and lots are removed, and these public names go with them. The headers `source/live_source_identity.hpp`, `source/exit_payload_readback.hpp`, `source/pine_input_domain.hpp`, `payload_readback.hpp` and `compat/pine/trail_ticks.hpp` are gone with all they held. From `source/pine_adapter.hpp`: `OriginRoster`, `BracketRoster`, `PlacementSnapshot`, `PendingScanCounter`, `RetirementPopulation`, `PlacementTable`, `detail::placement_audit_tombstones`, `detail::bind_tree_scratch_tables`, `detail::bind_id_pair_scratch_tables`, `source::detail::placement_audit_scan_hit` and most of its smaller records. From `PineExecutionAdapter`: `set_cache_policy_for_run`, `set_auxiliary_tables_directory`, `fixture_use_memory_auxiliary_tables`, `fixture_cohort_implicit_spill_interval`, `fixture_spill_predicate`, `fixture_auxiliary_disk_bytes`, `fixture_erased_digest`, `fixture_erased_rows`, `fixture_consumed_partial_exit_cycles`, `cohort_table_work`, `CohortHeapEstimate`, `cohort_heap_estimate`, `command_sequence_for_exit`, `RetirementWork` and `retirement_work`. The CMake option `PINEFORGE_PLACEMENT_AUDIT` is removed. The adapter state hash changes, so stored broker and extension hashes from 1.x do not match.
- 2.0.0, breaking for C++ code that calls `source::PineExecutionAdapter` itself: no order goes through this class any more. It holds a script's settings and risk limits, shows its waiting orders and folds its state hash. Gone are its calls `entry`, `order`, `close`, `close_all`, `exit`, `exit_with_leg_comments`, `exit_cancel_bracket`, `cancel` and `cancel_all`, the functions that a run called on it (`on_bar_open`, `on_tick`, `on_bar_close`, `on_applied`, and those that began with `flush_`, `resolve_` and `source_margin_`) and those for the phase of a closed trade. A script sends its orders with `strategy_entry`, `strategy_order`, `strategy_close`, `strategy_exit` and `strategy_cancel` of `PineStrategyHost`, as before.
- The Pine Script layer stays in the engine in 2.0.0.
- Stored state hashes of 1.16.0 can't be compared with those of 2.0.0: broker state v22, native consumer v14, source adapter v6. Compare hashes only within the same version.
- The state hash of a converted strategy takes in the order names and comments that an order, a call, an exit or a lot still uses, not every one that the run has met. The names of its entries all stay in it, because their order decides which lot a close meets first.
- 2.0.0: Rebuild every C++ strategy module and native host against the 2.0.0 headers and library. The C++ epoch moves from `engine_script_run_v20` to `engine_script_run_v23`, so an object built against earlier headers fails at link time instead of reading a changed layout.
- Native C programs built against 1.16.0: `PF_NATIVE_API_VERSION` moves from 1 to 2. Rebuild against the 2.0.0 headers; a version-1 struct is refused at create with `PF_NATIVE_E_STRUCT` from `pf_native_validate_callbacks_v1`, and `strategy_native_host_create_v1` returns `NULL` with `errno` set to `EPROTO`.
- Native C++ hosts: `PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V23` is new. `PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V20` (1.16.0) stays defined, so a host that checks for it still compiles.
- Remove `pf_native_callbacks_v1.on_margin_requirement`. There is no override; `strategy_native_margin_call_v1` reports the equity and the requirement behind the sale.
- Remove `pf_native_callbacks_v1.on_margin_check`. There is no callback to suppress a check.
- Remove `pf_native_callbacks_v1.on_margin_call_units`. There is no size override; `pf_native_margin_call_v1.units` reports the filled quantity.
- Remove `pf_native_margin_view_v1` from margin policy code. There is no view before the decision.
- Remove `pf_native_margin_decision_v1`. The caller can no longer supply `equity`, `required` or `force_breach`.
- Remove `pf_native_run_spec_ext_v1.margin_sizing`. Set `margin_call_multiple` (1.16.0: `margin_shortfall_multiple`) to a positive value; C has no default, the C++ default is `1.0`. A margin call sells the shortfall times the multiple, cut down to whole steps, and at most what is held; where that is less than one step there is no call. A Pine run cuts the shortfall down to whole steps before it applies its multiple of 4, and sells one unit when the shortfall is below one step.
- Remove `pf_native_run_spec_ext_v1.margin_check`. The engine decides when to check maintenance.
- Remove `pf_native_run_spec_ext_v1.margin_has_min_units`. There is no minimum quantity switch.
- Remove `pf_native_run_spec_ext_v1.margin_min_units`. There is no replacement minimum quantity.
- Remove `pf_native_run_spec_ext_v1.margin_equity_basis`. The caller no longer selects the equity basis.
- Remove `pf_native_run_spec_ext_v1.margin_level_base`. The caller no longer selects the liquidation level basis.
- `pf_native_liquidation_sizing_t` and its constants are removed with `margin_sizing`; there is no replacement enum.
- `pf_native_liquidation_check_t` and its constants are removed with `margin_check`; there is no replacement enum.
- `pf_native_margin_equity_basis_t` and its constants are removed with `margin_equity_basis`; there is no replacement enum.
- `pf_native_margin_level_base_t` and its constants are removed with `margin_level_base`; there is no replacement enum.
- `pf_native_margin_check_kind_t` and its constants `PF_NATIVE_MARGIN_CHECK_BAR_OPEN`, `PF_NATIVE_MARGIN_CHECK_AFTER_APPLIED`, `PF_NATIVE_MARGIN_CHECK_CALCULATION`, `PF_NATIVE_MARGIN_CHECK_FX_ROLL` and `PF_NATIVE_MARGIN_CHECK_INTRABAR_SAMPLE` are removed with `on_margin_check`; there is no replacement enum.
- `PF_NATIVE_CAPACITY_POINT_BUDGET` is removed. Use `PF_NATIVE_CAPACITY_IMMEDIATE`, the only capacity left: an order trades whole at its price. To trade at most so many units at each price, send several smaller orders: each at a price of its own, or, at the market, the next one when the program hears of the last one's fill.
- 2.0.0, breaking for native hosts: an order has no limit on its units per price any more, in C (`pf_native_request_v1.capacity_units`) and in C++ (`native_order::PointBudget`). Send several smaller orders instead, as above. Compile again: in `pf_native_request_v1` the fields from `owner` on lie 8 bytes lower, while its size stays 208 bytes on 64-bit systems.
- Stop reading `pf_native_working_v1.capacity_units`; a working order has no limit on its units per price any more. The fields from `remaining_units` on lie 8 bytes lower.
- `pf_trade_t` gains `entry_commission` at its end (`sizeof` 104 -> 112 bytes on 64-bit systems). Rebuild callers and update trade array mirrors.
- 2.0.0, breaking for native hosts: in C and C++, a trailing stop can only close a position. On an order that names units (`native_order::Transact`, C: `PF_NATIVE_INTENT_TRANSACT`) it closes at most what is held on the other side where its stop is met, and with nothing held there it ends without effect; 1.16.0 opened a position. On any other opening it is refused with `InvalidTrigger` (C: `PF_NATIVE_REJECT_INVALID_TRIGGER`), and the run goes on; in C, `strategy_get_last_error` says why until the callback returns. Open with a stop instead.
- 2.0.0: `PF_STREAM_ENGINE_LAYOUT_VERSION` advances from 20 (1.16.0) to 37. `pineforge-live` refuses a strategy module built with an earlier nonzero stamp before it creates the strategy, and names both versions: rebuild the module against the 2.0.0 headers.
- Changed: when a strategy library doesn't load, `pineforge-live` gives the system's reason, for example a version of the C library that the system lacks. 1.16.0 said only `cannot load compiled strategy library`.
- 2.0.0: the native order types live in the inline namespace `native_order_v9` (1.16.0: `native_order_v8`). Rebuild native C++ code that uses them.
- 2.0.0: in C++, `WorkingRequestCore::cohorts()`, `cohort_receipts()` and `nonempty_cohorts()` are removed, and with them `CohortView` and `CohortRoster`. Walk `cohort_lookup()` for all rosters, read one with `cohort_origins(handle)`, and read the receipts with `cohort_receipt_view()`. These build no list, and a read from scratch that fails throws.
- 2.0.0: one setting caps the memory of a run's stores: `--memory-limit BYTES` in `pineforge-run`, `run_json.py` and `pineforge-live run`, `PINEFORGE_MEMORY_LIMIT_BYTES` for all three and so for the container, or `PF_CACHE_KIND_TOTAL_MEMORY` in C. Data past the limit goes to local disk and is read back; results do not change. Without it, a run uses the defaults as before, or in a container with a limit what fits into it. The limit covers the engine's own stores. The price bars, the program itself, waiting orders, open positions and the script's own lists come on top. No store gets more than its default size, so a high limit does not make a run larger. A limit that is too small stops no run: the three programs take the smallest one, 437,664 bytes, in its place and say so on standard error. In C `strategy_set_cache_policy_v1` refuses it.
- Added: `--memory-plan` in `pineforge-run`, `run_json.py` and `pineforge-live run`, or `PINEFORGE_MEMORY_PLAN=1` in the container, prints how much memory a run needs, as one line of JSON, and runs nothing. `total_bytes` is the number for the whole program. For a backtest, `container_bytes` is the number for a container that keeps its files in memory, and `container_disk_bytes` the one for a container with a disk. Both count the strategy library and the generated source too. Trades, results and the target timeframe do not change the numbers. See [memory management](docs/pages/memory-management.md).
- Added: the plan of a backtest needs no bar file: `--chart-bars N`, `--aux-bars N` and a number of bars in place of a file name in the `--symbol-feeds` index stand for the bars. Its `formula` can be saved once for each compiled strategy; an app then works the number out for any symbols and any number of bars, without the program.
- Added: the plan of a backtest has room in its files for the most waiting orders, open lots and exits that `max_unfilled_orders` and `pyramiding` allow, also when all of them stand at once, and for the names of closed trades.
- Added: `--closed-trades N` in `pineforge-run` and `run_json.py`, or `PINEFORGE_CLOSED_TRADES`, says how many closed trades have room in the files that the plan counts, and so in every limit for files that is `auto`. Without it there is room for one on every bar of the chart. A run that makes more than that and needs more than its limit names the option and the number of trades that it had made. When a run with a report sink gives the rows of its closed trades back, the plan counts no room for them.
- Added: the plan of a backtest names its two sizes that grow with closed trades three times each: `files_bytes` and `container_bytes` with room for `closed_trades` of them, the same `_without_trades`, and what each trade adds, `_per_trade`. `container_refused_below_bytes` is the size of a container below which no run starts. It is no size to order.
- Added: `--process-memory-limit auto`, or `PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES=auto`, keeps the whole program inside its number, in all three programs on Linux. A number of bytes sets another limit; for a backtest it can be as small as the program, its bars and 12 MiB to work in. Results do not change; with the smallest limit a long run can take many times longer. What finds no room inside the limit goes to the disk. A run that may not write to a disk, as with `--profile jailed`, or that finds the disk full, still ends with `out_of_memory`. So can a live run: it ends with exit status 1 and names the option to raise; started again with a larger limit, it goes on from its ledger.
- Added: with `--profile jailed` the plan also names `scratch_area_bytes`, the size that the scratch area of the run should have.
- Added: `--work-file-limit BYTES` in `pineforge-run` and `run_json.py`, or `PINEFORGE_WORK_FILE_LIMIT_BYTES`, limits the work files of a run. A run that needs more ends with `run_resource_quota_exceeded`. With `auto` in the place of the number nothing is limited: the run compares its files with the room that its plan has for them, goes on when they take more, and says so in one line on standard error. `--profile jailed` refuses the option, because its scratch area has a size of its own.
- Changed: in a container that the system has limited, `pineforge-run` and `run_json.py` stay inside without a setting when their files lie on a disk. What has no room in memory goes to files, so a small container costs time, not results. Nothing is refused for it, and only when the disk is full too the run ends with `out_of_memory`. Beside a memory limit of your own the smaller one of the two holds. Where the files are memory, a run without a memory limit gives the engine's rows the room that fits into the container, in the same shares as `--container-memory-limit auto`. More of them go into work files then, and the report stays the same. There the system still ends a run that needs more.
- Added: `--container-memory-limit auto` or `BYTES` in `pineforge-run` and `run_json.py`, or `PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES`, is one limit for a container. `auto` reads the limit that the system has set for it. When the files of the run lie on a disk they take nothing of it, however many they are, and the program has the rest. Where they are memory, as in a container without a disk, both share it, also a report that goes into a file. The run looks where its files lie. When nothing tells, they count, and `--work-files disk` says that they lie on a disk. The option stands in the place of `--process-memory-limit` and `--work-file-limit`. With a disk what finds no room in the container goes there, and the run goes on. Without one a run that needs more ends with `out_of_memory` or `run_resource_quota_exceeded` and names the size of the container, and the size that holds the run where this one is smaller. A container without room for the program, its bars and 12 MiB to work in is refused before a bar is read, with `input="container_memory_limit"` and the smallest size in `minimum_bytes`. The message names the size to order first. The plan prints both shares, and with `--profile jailed` a scratch area that fits into the container. Beside a report channel the program that watches the run keeps a copy of the report. It has a share too, `report_channel_limit` in the plan, and counts in `files_bytes` and `container_bytes`, now also with `--profile jailed`.
- Added: `--work-files memory` in `pineforge-run` and `run_json.py`, or `PINEFORGE_WORK_FILES=memory` for these two, the image and hosts in C and C++, keeps every file that a run makes for itself in memory, also on a machine with a disk. In a container of `container_bytes` nothing of the run then goes to a disk. In the image the compiler's files go to `/dev/shm`, which Docker makes 64 MiB large: `--shm-size` makes it larger.
- Changed: a run keeps as many of its closed trades in memory as its readers come back to. The newest ones take about 0.3 MB, and one walk over all of them 0.5 MB. Who asks again for older ones gets more, up to 64 MiB as before, or up to the ledger's share of a memory limit. A size that the host sets is kept as it is. Results are unchanged.
- Added: where the work files of a backtest are memory, as in a container without a disk, they come on top of `--process-memory-limit`, because it holds the program alone. `pineforge-run` and `run_json.py` say so on standard error, and the run goes on. When the system has limited the container, it holds both, as with `--container-memory-limit auto`, so a run that finds too little room ends with a message. Without a limit they say there that the files count in the container, when the system has limited it. When the system then ends such a run, the image says so on standard error, with the size of the container.
- Changed: the code of lines, boxes and labels now stands in the engine's library, so a strategy that draws no longer compiles it again. Four short scripts with lines or labels compile in about half the time that they took with 1.16.0.
- Fixed: compiling a strategy in the image needs about 384 MiB, for a long script more. In 1.16.0 the system killed the compiler in a container of 512 MiB. With less than 384 MiB the image says so on standard error before it compiles.
- Added: under a `transpile error` line the image gives the code, the advice and the explanation of the first three findings. When the converter's own C++ doesn't compile, it says that this is our fault and where to report it.
- Added: a price file saved with a chart's "Download chart data" is read as it is, for the chart and for other symbols: with a column `time` in place of `timestamp`, in UNIX seconds or as dates with a time and an offset, and with the volume shown on the chart.
- Fixed: the days of another symbol whose file has no column `time_close`, such as one from "Download chart data", end with the hours that you give in its `session`, if they are stamped at the opening. A short day in `session_corrections` ends with its own. 1.16.0 gave each day 24 hours, so a chart of days showed another share's day one day late, on every bar.
- Added: where a run can't know when such a day ends, because its symbol has no hours or the file stamps its days at midnight or at their closes, it names the file on standard error: the day can show one day late. Weeks and months of a market with days off can't be read without closes, and that message now names the file and the way out.
- Added: a run that no symbol file gave a price step says so when its chart has prices between two steps of 0.01: once on the screen, and as `/diagnostics/price_step_not_given` in the report.
- Added: `--memory-record FILE` in `pineforge-run` and `run_json.py`, or `PINEFORGE_MEMORY_RECORD`, writes one line of JSON when a run is over: its number, its limit, the most memory it had, its bars, its trades and its error code.
- Added: `strategy_memory_plan_v1` (`pineforge/memory_plan.h`) tells a C host before a run how many bytes the engine needs in its stores and outside them. For a run with `calc_on_every_history_tick` it also names what one chart bar adds to the run's warnings, in `chart_bar_text_bytes` and `chart_bar_row_bytes`, and both programs count it. Bit 512 of `open_places`, `removed drawings` in a printed plan, says that the compiled strategy also keeps the drawings that the script has removed. Nobody knows their number before the run, so no plan counts them.
- Added: `strategy_write_run_warnings_v1` hands out the text of `strategy_get_run_warnings` in pieces and keeps none of it.
- Added: `strategy_set_aux_security_feed_borrowed_v1` installs a finer feed without copying it: the engine reads the bars where the caller keeps them. `pineforge-run` and `run_json.py` use it.
- Added: `--aux-security-feed FILE` with `--aux-security-input-tf TF` in `pineforge-run` and `run_json.py`, or `PINEFORGE_AUX_SECURITY_FEED` with `PINEFORGE_AUX_SECURITY_INPUT_TF` in the container, gives a run a price file with finer bars of the chart's own symbol. `request.security()` and `request.security_lower_tf()` read them; the chart's bars still drive the fills. Give both settings or neither.
- Added: new error values. `setting_rejected` with `input="process_memory_limit"`, `reason="value_below_minimum"` and `minimum_bytes` refuses a limit that is too small, before a bar is read. `strategy_library_incompatible` with `reason="setter_missing"` refuses a limit for a strategy library that is too old to count its memory; compile the strategy again.
- Fixed: a tick table that `strategy_set_syminfo_tick_table` cannot read is refused with `symbol_metadata_rejected`, field `price_tick_table`, as `pineforge.h` says; 1.16.0 gave `engine_invariant`. The published list of failure codes holds that field now, and every function that `run_json.py` and `pineforge-run` name under `missing` when a strategy library lacks it (#1778).
- Changed: a call that would make a matrix larger than 100,000 cells stops the run with `pine_runtime_limit` and `limit="matrix_elements"`. In 1.16.0 a matrix could grow on.
- 2.0.0, breaking for Pine scripts: a map ends at 50,000 pairs. The pair past that end stops the run with `RE10070` (`pine_map_capacity_exceeded`); in 1.16.0 a map had an end only where a setting gave it one.
- Added: where a run's arrays, matrices and maps end is a setting: `--limit-array-elements`, `--limit-matrix-elements` and `--limit-map-pairs` in `pineforge-run`, `run_json.py` and `pineforge-live`, `PINEFORGE_LIMIT_ARRAY_ELEMENTS`, `PINEFORGE_LIMIT_MATRIX_ELEMENTS` and `PINEFORGE_LIMIT_MAP_PAIRS` for the first two and so for the container, or `pf_array_elements_limit_set_checked`, `pf_matrix_elements_limit_set_checked` and `pf_map_pairs_limit_set_checked` in C. A number moves the end, and 0 takes it away; for maps, 0 used to mean the same as no setting. Without a setting a script's arrays end at 100,000 elements, its matrices at 100,000 cells and its maps at 50,000 pairs. A program on `NativeStrategyHost` has no end unless it sets one. A report names an end that isn't the default as `list_limits`.
- Added: `pine_runtime_limit` has one more word for `limit`, `string_length`: a string of a converted script would have been longer than 40,960 characters.
- Fixed: a number or a time zone that a script turns into a string is no longer cut short when there is no memory left for it. The run now ends with `out_of_memory`.
- Changed: `pineforge-run` and `run_json.py` read bar files in pieces, CSV files too. A long file takes no more memory to read than a short one.
- Changed: `run_json.py` and `scripts/run_strategy.py` read bars from a CSV file in much less time. They and `pineforge-run` share one reader, which goes through the file once and changes neither the bars nor the refusals. The two Python programs need a strategy compiled for this version; with an older one, and for a file with a column `time`, they read as before (#1641).
- Changed: after a run, `run_json.py` no longer takes the engine's report apart to check it value by value. Like `pineforge-run`, it checks the digest over the whole file and copies its rows and, with `--outputs`, the recorded values, which changes nothing in the report. With `--report-replay` it goes through both files once, side by side. It still refuses a run whose closed trades don't add up to the net profit in the replay, but no longer works out the equity at every point: `pf_sink.ReplaySinkReader(path, primary_path=...)` does that (#1641).
- Added: `pf_bar_csv_read_v1` (`pineforge/bar_csv.h`) gives a C host bars out of CSV text, and `pf_report_rows_take_v1` (`pineforge/report_sink.h`) gives it the rows and the recorded values of a report file as JSON text, also joined with the lines of a replay's file.
- Changed: `run_json.py --ohlcv-bin` checks the bars of the chart in much less time. What it refuses is unchanged.
- Added: `pineforge-run`, the program behind a run in the container, keeps the rows of its report in files without a name and reads them back itself. So a run doesn't wait for the disk, and one that is killed leaves no work file behind. A file that you name with `--report-sink` reaches the disk before the run ends.
- Added: a C host can give `strategy_set_report_sink_v1` a file without a name (`pineforge/report_sink.h`). Its rows go through the page cache, and the run waits for no disk.
- `pineforge-run --outputs` writes the recorded times, series and events to temporary files and doesn't keep them in memory.
- Added: a run can leave its whole result in one small binary file. `pineforge-run` and `run_json.py` write it with `--report-sink PATH --report-sink-format 2`, or into a pipe or a socket with `--report-sink-fd N --report-sink-format 2`. The file holds every row of the run and, behind them, the printed report byte for byte. `report_sink` in the printed report gives the number of rows of each table and a check sum over them, with a descriptor too. The strategy library must be compiled with this engine; an older one is refused with `strategy_library_incompatible`. A host in C or C++ asks for the file with `pf_report_sink_blocks_v1` or `pf_report_sink_fd_blocks_v1`. Without `--report-sink-format 2` the sink stays the text form. See `docs/pages/result-file.md`.
- Added: two readers for the small result file that a run writes with `--report-sink-format 2`. `docker/pineforge_result_file.py` reads it in Python with the standard library alone; started as a program it checks a file, says what is in it or prints a table as CSV. `include/pineforge/result_file.h` reads it in C99 and C++17, needs no library and takes no memory of its own. Both check the whole file before they give a value and name the byte where a file is wrong. The new page `docs/pages/result-file.md` describes every byte of the format, for readers in other languages. Under a report channel the file is checked and handed over like the text form.
- Changed: `run_json.py --profile jailed` without a report descriptor writes its report in pieces and no longer keeps the whole text in memory.
- Changed: a run of the jailed profile needs 58.3 MiB (61,128,704 bytes) less for its order tables than with 1.16.0. Their block keeps only the rows of replaced orders, 32 bytes for each bar of the chart. A host that calls `strategy_set_scratch_tables_v1` itself leaves every limit but `R` at zero. A strategy library from 1.16.0 still fills the other tables: compile it again before you run it with `--profile jailed`.
- Fixed: a run with `--profile jailed` could take many times as long as the same run without it. Each time a small work file was emptied and filled again, the engine gave a 1 MiB piece of the scratch area back to the system and then cleared the whole piece. It now keeps the piece and clears only the bytes that were in use. Results and the numbers of the memory plan are unchanged.
- Changed: the first report of a live run no longer keeps the trades and the equity curve from before the start in memory. The ledger now stores a first report above 1 MiB as a BLOB, with the same bytes, with and without `--native-event-retention window`.
- Changed: a live run waits up to 60 seconds, not 5, while another connection holds its ledger, also when it first looks at an existing one. If the wait ends without the lock, the message names SQLite's own error.
- Changed: a live run that starts again and plays its recorded inputs again is back much sooner. It reads the four return ratios of its committed inputs from the ledger and computes only the newest, and it works out the state of a bar once, not twice. With the default `--ratio-interval 1` the wait no longer grows with the square of the run's length. A run whose first report is above 1 MiB gets checkpoints as well.
- Added: `pineforge-live` goes on where it stopped. It saves the state of a converted script's run beside its ledger, in `<ledger>.state`. After a stop or a crash the next start loads it and plays only the inputs after it, where 1.16.0 played the warm-up and every input since the beginning. A state that is missing, damaged or of another run is passed over, and the start plays everything again as before. A program in C++, and a script whose request inside another one reads an object that is made anew on every bar and holds a `var` array, are not saved yet; such a run says so once and goes on. The file holds all closed trades and the equity curve, and `--max-ledger-bytes` does not count it: leave room for two of them in the ledger's folder. You can delete it at any time.
- Changed: a run with `calc_on_every_history_tick` keeps the coverage rows of its bars on disk, and `pineforge-run` and `run_json.py` write them into the report row by row. The text of the report is unchanged. When such a run is refused, `history_tick_coverage` holds the first row with a reason and `coverage_rows`, the number of rows; it no longer lists every row.
- Fixed: a run no longer grows in memory while a script places orders again and again and none of them fills, and not in its work files while it trades on every bar and places many orders after that. The event journal of a converted strategy now holds at most 1,024 rows and those of one bar, and its work file those of one bar, unless an order reader still has to read them.
- Fixed: `str.match` on a very long text ends the run with `pine_string_error` and reason `regex_resource_limit`. The program broke off before.
- Pine risk limits keep one count across windows joined by `U` in `session`, as 1.16.0 did for windows written with a comma. A comma now starts a new risk day.
- 2.0.0: In a script's session text, `U` joins windows on one grid, `A` sets the anchor, and a comma starts a new grid. A split session written with commas that expected one grid must now be written with `U` (for example `0930-1200A0900U1300-1600`). This also sets `session.isfirstbar` and `session.islastbar`: with a comma, the part after the break has its own first and last bar. A night and a day window on one grid are written the same way: `1900-0745U0830-1320` for corn, wheat and soybeans. In a native program, in `TimeframeAggregator` and in the calendar functions a comma still joins the parts of a day on one grid, which counts from the start of the first part. Only where one part runs over midnight with most of its time before it, and the break behind it is no longer than the day part (`0845-1345,1500-0500`), does each part count from its own start. The hours `0930-1200,1300-1600` therefore count from 09:30 there; 1.16.0 counted this one text from 09:00, and `0930-1200A0900U1300-1600` gives those bars. The free functions that take the hours as text (`session_intraday_bucket_open_ms`, `session_intraday_bucket_end_ms`, `tf_change`) read them as a script does; 1.16.0 joined the parts there, too. For a native program's hours use the class or `native_calendar::interval_containing`.
- Changed: Pine runs use the exchange rate at each chart bar's open for the whole bar; 1.16.0 could change it inside a bar. Before matching, the opening margin check comes first, then the roll check. A native run takes the rate in force at each price's own moment; `NativeRunSpec::account_fx_at_bar_open` gives it the script's rule (in C the field of that name, with `PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN`).
- 2.0.0: `strategy_stream_push_calculation` and `BacktestEngine::stream_push_calculation` mark a live calculation at the latest trade price. Scripts declaring `calc_on_every_tick` read the running bar at these points. The ordinary closing calculation still runs. Each calculation starts from the script as the bar before left it; a `varip` keeps its value. From the first mark on, a script's orders and its account meet the marked prices only, not each trade between two marks. Without marks a script that calculates at the close meets each trade, as in 1.16.0, and one that declares `calc_on_every_tick` meets the trade that opens a bar and, at the close, the rest of the bar's way. A C++ program reads the running bar at a mark too if its `NativeStrategyHost::native_stream_marks` says so; by default a mark does nothing for a program.
- Changed: when a script's order is sized from equity, the money is rounded to ten significant digits, a fee per order then comes off it, and the size is cut to whole steps. Nothing is rounded in between. At the edge of a step the size can differ by one step from 1.16.0 (#1743).
- Changed: a close or an exit of a share (`qty_percent`) is cut to whole quantity steps, one step at least, with the percentage as the computer stores it. 33.3 is stored a little below 33.3, so 33.3 percent of 1 unit at a step of 0.0001 closes 0.3329; 1.16.0 closed 0.333. In the same way 0.3 percent of 1,000 whole units closes 2; 1.16.0 closed 3. Three exits of 33.3, 33.3 and 33.4 percent of 1 unit leave 0.0003 open.
- Changed: a native margin call trades at once, at the price where the account's look finds the shortfall and with the run's slippage; by default 1.16.0 used the calculated liquidation price. The account looks at an opening, at every corner of a bar's way, behind every fill and at the close, so one bar can have a second call, and a shortfall at a close is sold there even where the next opening would have ended it. The program's orders that this price has reached trade first; at an opening 1.16.0 looked at the account before them. A call is not listed among the working orders before it trades. To be sold at the calculated level instead, send a stop of your own at `native_liquidation_price()`.
- 2.0.0: `strategy_pending_order_get` reports the equity, price and default quantity that an order was sized with, and `NaN` where a value doesn't exist. The list shows queued orders first, then the active prices of open lots, then waiting exits, so one exit can give several rows or none.
- Changed: some fields that `strategy_pending_order_get` fills are always empty now (0, `-1` or `NaN`): `created_seq`, and those on an order's replacement history, fill cursor, recalculations, admission and sizing reviews, paired orders, reservation changes, dormant brackets and the history of an exit's legs. Among them is `short_seed_collision_role`, in which 1.16.0 wrote 1, 2 or 3. The layout is unchanged. `incarnation` identifies an order.
- Changed: a `strategy.exit` for an entry that has no open position and no waiting order is not kept and adds no row to `strategy_pending_order_get`; 1.16.0 kept a row that could never fill and dropped it when that entry opened.
- Changed: withdrawing a resting entry or order with `strategy.cancel` withdraws its whole cancel group, even on a later bar. In a reduce group of a Pine script, a fill lowers the orders on its side and cancels those on the other side; 1.16.0 only lowered them. An exit that still waits for its entry no longer loses units when another order of the group fills first. In a native program a cancel still leaves the rest of its group alone, and a fill still lowers every order of its reduce group, whatever its side; with `NativeOrderRules::group_ends_other_side` it does what a script's fill does.
- A second `strategy.cancel` of an entry that the same calculation already cancelled no longer changes how a later entry of that name and its waiting exit fill.
- `strategy.risk.max_intraday_filled_orders` counts the orders that fill. An entry that `pyramiding` refuses doesn't count, and a close that fills counts once. Every order reached at the same price still fills; then the position is closed, after a closing price at the next open. Where the order that reaches the limit fills at a bar's opening, the position is closed at the opening price, too. 1.16.0 could close a long position there at the bar's high and a short one at its low: with `slippage`, or where a stop or limit entry met an opening between two ticks.
- Changed: `strategy.risk.max_intraday_loss` is checked whenever the price changes and after every fill, so it can close a position earlier than 1.16.0 did. A loss found at the closing price closes the position at the next open. A losing day counts open profit as well as closed trades and fees.
- Changed: a limit in percent on the daily loss or on the drawdown, of a script or of a native run, is reached when the loss is at least the day's base, or the highest equity, × (percent / 100), with percent / 100 worked out first. 1.16.0 divided by 100 last, so a loss of exactly the limit can act one check earlier or later, and the sum that a native run's event names can differ in its last bit. A day that begins with an equity at or below zero reaches its limit in percent at once; 1.16.0 had none on such a day. In a script an equity that is not a number reaches a limit in percent too, and later calls are refused. A script's daily loss limit in cash is reached only on a day that begins above zero (#1682, #1760).
- With `process_orders_on_close`, a live bar built from single trades fills its closing orders at the bar's close, like a bar delivered whole. Before, orders could wait for the next bar's first trade.
- A trade's run-up and drawdown take in every price printed while it was open, the bar's open and the price at which the trade opened included, and every fill it stayed open through. A Pine run counts prints on the nearest whole tick and fills with their slippage. There a trade that opens and ends at the same price in one round of fills has a drawdown of 0, also with a commission and also when its exit has a trail. A trade whose exit has an infinite `trail_points` counts a price of 0, as a chart platform's report does: a long one shows its whole value as drawdown, a short one as run-up. 1.16.0 left that price out.
- A `strategy.exit` with an `oca_name` still works after an entry of a cancel group of the same name fills, also when the exit was waiting for its entry.
- API removal: `BacktestEngine::session_template_knows_early_close()` is removed. No engine code calls it. On a day that ends early a native program's own series still go by the instrument's class, as in 1.16.0.
- Changed: a script's ordinary order is checked against the account. An order that adds to a position is refused when the margin left doesn't cover it. So is an order that makes a position smaller when what is left can't be funded; 1.16.0 let both through. Use a close when a reduction must always go through. A stop that turns a position is checked against the equity of the bar that sent it.
- Native C hosts on ABI 10: rebuild modules with the current full
  `pf_native_callbacks_v1` table. Check `pf_native_validate_callbacks_v1`
  before creating the host. If a shorter version-2 table sets `on_close_units` or
  `on_precommit`, validation returns `PF_NATIVE_E_UNSUPPORTED` and host
  creation returns `NULL` with `errno` set to `ENOTSUP`.
  With the full table, `on_close_units` supplies the quantity for a
  `PF_NATIVE_INTENT_HOST_SIZED` close after the optional price callback.
  The close can bind to a cohort or wait for an opening with book scope.
  `on_precommit` can admit or refuse an execution before settlement.
- Exit fills follow the close rule: FIFO takes the oldest lots first and ANY takes the covered trade's own lot first, including when an entry and its exit limit fill at the same open (#1483).
- A weekly request waits for the next week's first bar when the symbol calendar lists an unprinted final session. Refs #1117
- A weekly request starts at its first listed session and confirms on its last scheduled daily bar, including a shortened week. Refs #1387
- Changed: data of a higher timeframe is complete on its last input bar; 1.16.0 could wait for the next one. Where the last price of a day comes before the session's close, the list of trading days or, without one, the type of the symbol says whether the request waits for the next trading day's first bar. Refs #1117, Refs #1387
- A request reads its own closing time and clips its last intraday bucket at the dated session close on both regular and short days. Refs #1519
- Added: a run can take the symbol's holidays and single dates with hours of their own; 1.16.0 knew neither. For the chart call `strategy_add_syminfo_session_holiday` and `strategy_add_syminfo_session_correction`, for a requested symbol give `strategy_set_symbol_facts` the fields `session_holidays` and `session_corrections`, and in a native program set `NativeRunSpec::session_holidays` and `NativeRunSpec::session_corrections`. The bundled runners read both lists from `syminfo`. A date whose hours are the word `DAYOFF` is a day off, as if it stood in `session_holidays`. Hours that can't be read refuse the run, and the message names the date.
- With these lists, each trading day uses its own entry in the session corrections, also when several days in a row have one. A holiday without an entry of its own counts toward the next trading day. `time("D")`, `time_close`, `time_tradingday`, the first and last bar of a session and daily, weekly and monthly requests all read these hours. Bars in minutes count from the day's own opening and end with its close: with the hours `1100-1600`, `time("240")` is 11:00 and then 15:00, and `time_close("240")` is 15:00 and 16:00. `session.ismarket`, `session.ispremarket` and `session.ispostmarket` still read the recurring hours. A bar behind the early close of such a day, while the usual hours still run, belongs to no day: `time("D")`, `time_close("D")` and `time_tradingday` are `na` there, and the next day begins without a `timeframe.change("D")`.
- With these lists, trading on a listed holiday opens the trading day after it. `time("D")` and its change, daily requests and the default `ta.vwap` anchor keep that one opening until the day ends, and a week, a month or a period of several days that starts with such a day opens there too. The night before a holiday stays in the session. The next session has its own `session.isfirstbar` and starts the daily limits of `strategy.risk` anew, unless `U` joins its night to the holiday's day window.
- Fixed: a night before a day off now counts for the next day that trades on every market with a night, also when the day has a morning and an afternoon part and when the night ends before midnight. 1.16.0 did so only for some hours with exactly one night over midnight and one day part, such as `1500-0500,0845-1345` but not `1700-0100,0900-1500`; elsewhere that night was a trading day of its own. Requested days, weeks and months, `time("D")`, `time_close("D")`, `timeframe.change`, `time_tradingday` and `ta.vwap` move there, and with them the trades that read them.
- Fixed: a day requested with `request.security` now holds the night before a day off together with the next day that trades, also when no list names the day off and only the chart's bars show it. In 1.16.0 that night could be a requested day of its own, so the series had one bar too many there and the values of the day before were those of the night alone.
- Fixed: over history a `request.security` for a day or a week with `lookahead` on has the same days and weeks as one without it, on hours that begin with a night, such as `1500-0500,0845-1345`. The night before a weekend or a day off opens the next day that trades, and its week. 1.16.0 read that night as a day of its own, dated Monday's day part to Sunday evening, when nothing traded, and gave the week without its first night.
- With these lists, a trading date can have hours that go back over a holiday that trades, such as `1830F4-0316F3U1015F-1431FU1830F-0316U1015-1431`. The holiday's last bar then keeps its full length: `time_close` of the 15-minute bar of 14:30 is 14:45, and 14:31 on the date itself.
- Changed: on an intraday chart whose `session_kind` is `regular` (the default), bars outside the regular session do not enter a requested daily value: it is final on the last bar of the day's session. A chart that has such bars gives the run's `session` the hours the chart covers and sets `session_kind` to `extended`; then they count.
- Fixed: on an intraday chart whose data has bars before the open or behind the close of the run's hours, a requested week or month holds the bars that open inside the hours alone and ends with the last of them, as a requested day does. With the hours `0930-1600` and bars from 08:00 on, a week ended on Monday at 09:15 in 1.16.0, with all early bars from Monday to Monday in it, and now ends on Friday at 15:45; a month ended at 09:15 on the first day of the next one and now on its own last day at 15:45. A date that trades behind its hours alone, such as the evening of a holiday, still counts with these bars, also if the run lists it as a day off. A chart that shows such bars sets `session_kind` to `extended`, and there they count if it gives no `regular_hours`.
- Fixed: a chart of days, weeks or months that the run joins from shorter bars goes by the same hours: it leaves out the bars before the open and behind the close, so it has the bars that a request shows. It goes by the clock on every date: one that closes early, has other hours of its own or isn't named by the hours, such as a Saturday beside `1700-1600:23456`, keeps its bars inside the usual ones. A date that trades behind its hours alone, such as the evening of a holiday, keeps these bars, also if the run lists it as a day off. 1.16.0 took every bar in. An early bar went into the day before, and Monday's early bars were a bar of their own on a chart of days, dated Sunday. A day, week or month requested with a fixed timeframe came one chart bar late there. The run says how many bars it left out (`bars_outside_named_hours`). To count every bar, set `session_kind` to `extended`. On hours with a night apart from the day, such as `1500-0500,0845-1345`, the chart takes every bar as before.
- Fixed: on an intraday chart with early and late bars that gives its `regular_hours` beside the `session_kind` `extended`, a requested day, several days, a week or a month hold the regular hours alone. With `0400-2000` and `0930-1600` a requested day opens at 09:30 and has the prices and the volume from there to 16:00; with lookahead it shows from the bar of 09:30 on. It still ends with the last late bar, at 19:45 on 15 minutes. 1.16.0 had neither setting. It opened such a day at 04:00 and counted every bar, as a run without `regular_hours` still does.
- Fixed: on a chart with early and late bars, `time()`, `timeframe.change()` and requests of a timeframe in minutes count from the first early minute also on a day without an early trade, if the run gives its `regular_hours` beside the `session_kind` `extended`. 1.16.0 had neither setting. With the exchange's own daily bars, stamped at the regular opening, it took such a day for one that opens late and counted from 09:30 instead of 04:00.
- Fixed: one bar that opens exactly at the close, such as 16:00 for `0930-1600`, with no other bar behind it before the next session, is the closing print and belongs to the day that ends, in every request for a day, several days, a week or a month. 1.16.0 left it out where the script works out the timeframe while it runs: a day ended at 15:45 there on a 15-minute chart, without the print. If more bars follow, that one is late trading and stays out with them. So does each such bar once the data have shown trading outside the hours, by an early bar or by a second one behind a close, as a share's 240-minute bars from 04:00 to 20:00 do. A live run can't know what follows and takes the bar; a day waits for its print if the day before had one, and ends with the next bar if none comes. Behind a close that `session_corrections` or `symbol_calendar_days` puts earlier a feed without late trading can go on. So there the bar is the print only where the day before ended with one. 1.16.0 had every bar of such a date in a requested day, and left those from the early close on out of a requested week if the timeframe is written in the script. A feed that has announced its prints (`closing_prints`) needs neither sign, in a live run and over history.
- Added: `NativeRunSpec::session_kind` = `"regular"` leaves the bars outside the hours out of a native program's own series of days, weeks and months. The closing print, one bar that opens exactly at the close with no other behind it, still counts. Without it every bar counts, as in 1.16.0. The word is part of the run's identity.
- Pine adapter: `request.security` and `request.security_lower_tf` admit bars opening at or after midnight UTC on the stated start date (otherwise the first loaded chart date). A weekly or monthly bar that is loaded first counts from the opening of its week or month, even if it carries a later day. Earlier same-date bars count toward fixed EMA and SMA warmup. A bar of several days, a week or a month that began before that date reads `na` until the first whole one has closed; 1.16.0 gave the part it had, unless `security_range_start_na_warmup` was set. (#1359, #1421) On a chart of days or longer, 1.16.0 also took the earlier bars of a second feed, so an average in the request began earlier.
- Changed: `strategy.risk.max_cons_loss_days`, `max_intraday_filled_orders` and `max_intraday_loss` count each session behind a comma as a day of its own (#1382, #1364).
- 2.0.0, breaking: the settings `session_legs` and `chart_ema_na_warmup` are gone. A run that gives one of them stops before its first bar with `setting_rejected` (`removed`), whatever the value is. In 1.16.0 `session_legs` set to `leg` made each part of a session a day of its own for two daily limits; the session text says that now: a comma begins a day, `U` continues it. `chart_ema_na_warmup` set to `0` let an average on the chart start with its first value; it is empty now until it has its full length, so start the data earlier for earlier values.
- 2.0.0, breaking: eight more settings of 1.16.0 are refused in the same way, and the message says what to do. `security_range_start_na_warmup` is called `security_range_start_ms` now. In place of `day_starts_before_first_trade` give the hours: with `1700-1700` a day starts at 17:00. Leave out `security_chart_only_range`, `historical_security_lookahead_projection`, `flat_retained_child_fresh_parent_order`, `intraday_cap_skip_noop_market_fills`, `intraday_cap_defer_pooc_close` and `intraday_cap_count_pooc_full_close_fills`: there is one rule for every run now. `margin_zero_cover_full_liquidation`, which 1.16.0 never read, is refused as well: leave it out. A C++ program that works without the Pine layer can't set `day_starts_before_first_trade` either: the hours of the market say where its day starts. The [upgrading guide](docs/pages/upgrading-2.0.md) has a line for each setting.
- The public C++ headers drop `PineRiskState::cons_loss_legs`, the struct `SourceDayLedger` and `PineExecutionAdapter::SourceMarginMoney`. The four separate loss and drawdown amounts of `PineRiskState` are now `drawdown.amounts` and `intraday_loss.amounts`, which hold a cash and a percent limit each. (#1382, #1364)
- With valid currency codes, `request.currency_rate` returns 1 for a currency's rate to itself without a supplied rate, even when the account and symbol currencies differ or the symbol names no currency (pineforge-4pass/pineforge-codegen-oss#627).
- An order aimed at a later point in a bar now waits for that point even when the price repeats. An order aimed at the current print can still fill there. (#1474)
- A map whose values are object handles that declare `map_reference_value` can be checkpointed: a restore puts back which object each key refers to, and the objects' owner restores their fields.
- 2.0.0, breaking: the record that `scripts/run_strategy.py --fingerprint-json` writes takes each input from the strategy library: its type, its default and the value in force. 1.16.0 took type and default from the text of `generated.cpp` and the value as it was given, so `double` is now `float` and a given `"8"` is the number 8. A library without the checked settings interface (`strategy_settings_api_version`) gets `null` for each setting, with the reason `foreign_unverified_source`; one that has the interface and leaves out a setting of the strategy is refused, with the name of the setting (#1597).
- 2.0.0, breaking: the report of a strategy library without the checked settings interface (`strategy_settings_api_version`) no longer names values for its settings. The fingerprint holds `null` for each of them, with the reason `foreign_unverified_source`; 1.16.0 took them from the text of the C++ file where it knew the form. Trades and numbers are the same. Convert the script again and build the library from that, and the report names them. The reasons `ambiguous_binding`, `duplicate_title`, `macro_argument`, `receipt_unavailable`, `unsupported_binding`, `unsupported_default` and `unsupported_override` are gone.
- Changed: with `calc_on_every_history_tick` and the bar magnifier, a market order trades at the price of the calculation that sends it, and one sent at the close of a magnifier bar at the opening of the next one; 1.16.0 let it trade at the bar's next point. The input bars have to divide the chart's timeframe, the magnifier's step and the opening of each part of the session: a 15-minute chart with steps of 2 minutes needs one-minute bars.
- Changed: with `calc_on_every_history_tick` and the bar magnifier, a chart bar that opens or closes at the same price as its first or last smaller bar gets one calculation there, and `history_tick_coverage` counts one; 1.16.0 had two.
- Fixed: with `calc_on_every_history_tick`, `volume` grows inside the chart bar: each of its four calculations adds a quarter of its volume, and with the bar magnifier each of a smaller bar's four calculations a quarter of that bar's. The last calculation reads the chart bar's own volume. `ta.vwap`, `ta.obv` and whatever else reads the volume of the running bar follow. 1.16.0 left out the smaller bar that was still running, and without smaller bars it gave 0 before the last calculation.
- Changed: a script with `calc_on_every_history_tick = true` is calculated at every history tick in every run over history. 1.16.0 calculated it once a bar, with the warning `PF-W1554`, when the run changed a strategy setting such as the capital, the commission or the size, had a forming or suppressed last bar, a chosen range, bars of warm-up or a series of exchange rates. The trades of such runs can change.
- Under `process_orders_on_close`, a trailing exit placed by the closing calculation now fills at that close when the closing tick reaches its stop, even when the same exit also names a protective stop.
- A non-finite operand makes both `==` and `!=` false. Ordered float comparisons still order infinities by sign and apply the comparison band only to finite values. (#1500)
- `na()` now recognizes either infinity, and `str.tostring` prints `NaN` for one, but `NaN%` with `format.percent`, `NaNT` with `format.volume` and `Infinity` or `-Infinity` with `format.mintick`. The full-series and series-length SMA now skip these samples like the fixed-length SMA. EMA reports `na` on that bar and resumes from its preceding value; running sums handle the sample as missing. (#1500)
- Changed: for finite inputs near the largest double, `ta.hma` of length 4 on `[1,1,1,1,5e307,1]` now returns about `1.22e307` instead of minus infinity.
- Changed: for finite inputs near the largest double, `ta.mfi` is `na` when the sum of its rising or of its falling flows is too large for a double (length 2, source `[1,2]`, volume `[1,1e308]`), unless nothing fell, which is `100`; 1.16.0 gave `100` or `0`.
- Changed: for finite inputs near the largest double, `ta.rsi` of length 1 on `[-1e308,1e308]` now returns `na` instead of `100`: the difference overflows and is treated as missing.
- Changed: in a script, `ta.rsi` gives 100 when the average loss is at most 0.0000000001, and otherwise 0 when the average gain is; 1.16.0 needed exactly 0, as the C++ class `ta::RSI` still does.
- Changed: `ta.stoch` keeps its last value while the source is `na`; 1.16.0 gave `na` when the highest or lowest value was missing as well.
- Changed: `ta.cross`, `ta.crossover`, `ta.crossunder`, `ta.highest`, `ta.lowest`, `ta.pivothigh` and `ta.pivotlow` skip an infinite value and compare the ordinary numbers around it. 1.16.0 took an infinite value as the largest or smallest number.
- Changed: `ta.rising` and `ta.falling` count the moves in a row, and only two calls in a row that both have a value move the count. An `na` keeps it, and so does the value right behind the `na`: on `1, 2, na, 3, 4`, `ta.rising` with length 1 is true from the `2` on, also on the `na`, and with length 2 it is true on the `4` only. 1.16.0 gave false on the `na` and compared the values on both sides of it. An infinite value counts as `na`; 1.16.0 took it as the largest or smallest number. (#1756)
- Changed: `ta.change`, `ta.mom` and `ta.roc` give `na` when they read an infinite value; 1.16.0 could give an infinite result. `ta.cmo` and `ta.mfi` take it for a missing one, so the step back from it is no change; 1.16.0 counted it as a fall or a rise.
- Changed: `ta.stdev`, `ta.variance`, `ta.median` and `ta.mode` skip an infinite value like a missing one, so it no longer counts toward their length. While it was in the window, 1.16.0 gave 0 for `ta.stdev` in its default form and `na` for `ta.variance`, and the other two counted it like a number.
- Changed: `ta.stdev(source, length, false)` takes the same running sums as `ta.stdev(source, length)` and divides by `length - 1`. Its last digits can differ from 1.16.0, which went over the window twice. A long length no longer costs time on every bar.
- Fixed: `ta.rsi`, `ta.mfi`, `ta.cmo`, `ta.cum` and `ta.vwap` over a missing value in their source. A change is taken against the bar before, so an RSI has no value on the gap and on the bar after it. `ta.cum` is `na` on the gap, and a VWAP stays `na` from the gap until its anchor starts again. `ta.mfi` counts its length in bars that have a price, and the first price after a gap counts on both sides, as the very first one does. `ta.cmo` takes its falls from the changes that are there. 1.16.0 went on over the gap, but for `ta.cmo`, which had no value as long as the gap lay in its window (#1783).
- Fixed: the functions of a window over a missing value in their source. `ta.variance`, `ta.median` and `ta.mode` keep their value on such a bar; 1.16.0 gave `na` there. `ta.correlation` works with the last values that are there, for each source and for their product by itself; 1.16.0 had no value as long as the gap lay in its window. While a gap lies in their window, `ta.percentile_nearest_rank` and `ta.percentile_linear_interpolation` can give another value than 1.16.0, because a new value finds its place before the oldest one leaves. In C++, `ta::PercentileNearestRank` with a missing percentage gives the lowest value; 1.16.0 gave `na` (#1783).
- Fixed: `ta.sar` in a branch that some bars skip starts on the second bar of the chart or of the request, and on no other. When the branch skips this bar, the call gives `na` for the whole run; 1.16.0 started with the second bar that reached the call. After that the line stays below the lows, or above the highs, of the two bars before, and these are two bars of the chart: on a bar that skips the call the function keeps the high and the low of its last call. 1.16.0 took its last two calls, however far back. A script with `ta.sar` below `if close > open` can trade otherwise than before (#1800).
- Fixed: `ta.linreg` with a length of 1 gives `na`, because one value has no slope. 1.16.0 gave the value itself (#1796).
- Fixed: the last digit of `ta.percentrank`. Seven of 25 values are 28 percent; 1.16.0 gave 28.000000000000004 (#1794).
- Fixed: the last digit of `ta.percentile_linear_interpolation`. At 58 percent of the numbers 0 to 24 it gives 14; 1.16.0 gave 13.999999999999998 (#1794).
- Changed: `ta.supertrend` takes a constant or input factor of minus infinity for a missing factor; 1.16.0 stopped the run.
- Changed: where some bars skip a call, `ta.change`, `ta.mom`, `ta.roc`, `ta.swma`, `ta.alma`, `ta.percentrank`, `ta.wma`, `ta.hma`, `ta.dev`, `ta.cci` and `ta.cog` now read their source by the chart's bars, and a skipped bar shows the value given last. On every second bar, `ta.change(close, 2)` compares with the close of two bars ago; 1.16.0 counted only the bars that ran the call and took the close of four bars ago. A script with `ta.wma(close, 5)` below `if close > open` can trade otherwise than before.
- Changed: `ta.linreg` and `ta.rci` keep one place for each of the last `length` + 1 bars. A bar that skipped the call shows what its place held before, 0 at first, and the first value comes when the chart has enough bars; 1.16.0 counted only the bars that ran the call.
- Changed: in `ta.wma` and `ta.hma` a bar without a value keeps its place and shows the last value before it, and `ta.dev` and `ta.cci` are `na` while one of the last `length` bars has no value; 1.16.0 left such a bar out. On `10, 20, na, 30`, `ta.wma` with length 3 ends on 25, where 1.16.0 gave 23.33. `ta.rci` repeats its value on a bar without one and reads what that bar's place held before; 1.16.0 gave `na` there and left the bar out. An infinite value counts as missing in all five.
- Changed: `ta.pivothigh` and `ta.pivotlow` look at the last `leftbars + rightbars + 1` values they were given, and the pivot stands where the highest or lowest of them lies exactly `rightbars` bars of the chart back; 1.16.0 counted only the bars that ran the call. A bar without a value behind the pivot no longer hides it: on `1, 3, na`, `ta.pivothigh(1, 1)` is 3 on the last bar, where 1.16.0 gave `na`.
- Changed: for their true range, `ta.dmi`, `ta.kc`, `ta.kcw` and `ta.supertrend` now read the close of the bar before, also when that bar skipped the call, and so do `ta.atr` and `ta.tr` inside a request. 1.16.0 took the close of the last bar that ran the call, and none at a first call on a later bar.
- Changed: as long as its average true range has no value, `ta.supertrend` gives direction 1 on the chart's first `atrPeriod` bars and after them `na` with direction 1 and 0 with direction -1 in turn. Only a call that skipped bars or began late gets that far; 1.16.0 kept direction 1 there.
- Changed: the same rules hold for `ta.mom`, `ta.roc`, `ta.alma`, `ta.linreg`, `ta.percentrank`, `ta.wma`, `ta.dev`, `ta.cci` and `ta.cog` with a length that changes from bar to bar: where some bars skip the call, they read the chart's bars. 1.16.0 counted only the bars that ran the call.
- Changed: a constant or input length of 0 or less stops the run when the call first runs, as 1.16.0 already did for `ta.sma` and most others, also in `ta.alma`, `ta.linreg`, `ta.percentile_linear_interpolation`, `ta.percentile_nearest_rank`, `ta.percentrank`, `ta.stdev`, `ta.variance` and `math.sum`; there 1.16.0 gave `na` on every bar. A percentage below 0 or above 100 stops the run as well; 1.16.0 took the lowest or the highest value of the window.
- Changed: on a window whose values are all the same, `ta.cci` repeats the value of the call before, and gives 0 only when that call had none; 1.16.0 always gave 0. On `4, 9, 16` and then 7 on every bar, `ta.cci` with length 5 stays at about -41.67 from the fourth 7 on, where 1.16.0 gave 0 from the fifth. (#1792)
- Changed: `math.random` with a seed now gives the numbers of Java's standard generator (`java.util.Random`), one stream for each place in the script and each seed; each execution takes the next number, so a loop gets a new number on every pass. `pine_random` and `deterministic_random` are gone: convert and compile your scripts anew. In C++ use `math::RandomStream`, one object for each place that draws.
- `PF_ABI_VERSION` is 10. Rebuild modules built against 1.16.0 (ABI 7), which added the exit's requested percentage to the public source-adapter placement struct (#1461, #1462). ABI 8 reserved `on_close_units` and `on_precommit` in the native C callback table. ABI 9 added the symbol's country, session corrections and holidays to the native run spec and extended the trade and sink summary records. ABI 10 covers the order machine and the pending order mirror.
- Fixed: calling a trailing exit again with a new offset keeps the trail's start and best price and applies the new offset from that call. 1.x could close the position at a price the bar never traded.
- Fixed: `strategy.max_contracts_held_all`, `strategy.max_contracts_held_long` and `strategy.max_contracts_held_short` are measured after every fill that opens or adds, so they include a position that grows and shrinks within one bar. (#1631)
- Changed for native hosts: the largest position (`max_contracts_held_all()` and its long and short siblings) counts every fill under `HostRecorded` and `KernelRecorded`; 1.16.0 looked once in each calculation. Under `KernelRecordedAtHostMarks` it is the largest one at the host's own marks, as in 1.16.0, unless the run sets `report_every_look`.

### Orders and sizes

- Added: the page [The order machine](docs/order-machine.md) lists the rules by which the engine takes, matches and books the orders of a script and of a native program.
- Changed: without a declared quantity step, the size of an entry or a plain order keeps its first six digits, cut down and never finer than 0.00000001, also when the script writes the size in the call; whole units are never cut. A strategy that puts its whole account into every order therefore keeps trading. 1.16.0 cut nothing off and left such an order out wherever the next bar opened even a tick higher. Other sizes without a step, and a native host's own sizes, are cut down to 8 decimals. An order below 0.00000001 unit is not placed; 1.16.0 used the size as given. A step finer than 0.00000001 gives no smaller sizes.
- Changed for native hosts: without a declared quantity step a position is counted in units of 0.00000001; a size is cut down to it where it opens, and so are the units of a margin call. A program that closes by the sizes it sent, by their sum, by parts of them or by the position it reads ends flat, and an order that would leave less than one such unit of a lot closes that lot whole. An order of less than one such unit is refused at the call with `InvalidQuantity`; one whose size the host names only at its fill ends there with `UnrepresentableQuantity`. What is left of a lot reads as the decimal number: 1.5 less 1.3 is 0.2; 1.16.0 gave 0.19999999999999996.
- Changed: in a Pine script, an explicit size just below a whole number of quantity steps is cut down; 1.16.0 could round it up. Check sizes close to a step, especially for reversals. In a native program a size that misses a whole number of steps by its last bits alone still counts as that number, and any other is still refused with `OffGrid`.
- Changed: in `strategy.exit` and `strategy.close` a `qty` below one quantity step counts as not given: the call takes its `qty_percent`, or everything it is for. 1.16.0's exit closed the fraction.
- Fixed: `strategy.close("", qty = 1)`, a close without the name of an entry, closes the size in its `qty` or `qty_percent`; 1.16.0 closed the whole position.
- Changed: a book counts sizes in whole steps and has room for 2^63 of them. A script whose symbol declares a quantity step counts in that step. A script without one, and every native program, counts in units of 0.00000001, which is room for about 92.2 thousand million units. Where an order needs more, this unit becomes ten times, a hundred times as large and so on, up to a whole unit, as long as every open lot, every waiting order and a program's declared step stay whole numbers of it. Very large sizes therefore trade as in 1.16.0. The count alone decides: a native program's order for 0.00000001 units beside 200,000,000 trades, although the position then reads as before; 1.16.0 refused it with `UnrepresentableQuantity`. What a fill takes off a native opening of its group counts in the same way, also 0.00000001 off 200,000,000, which 1.16.0 left out. An entry or a plain order that still can't be counted is refused and the run goes on: a native program gets the reason, a script the run warning `order_size_not_counted`. In a native program a close, a stop or a target that names more than is held closes what is held, whatever its size. A script's own size above 1,000,000,000,000 units stops the run with `RE10024` in an entry, a plain order and `strategy.exit`, and in a close with `close_entries_rule = "ANY"`; with `"FIFO"` a close is cut to what is held before it is checked. Only a size of more than 2^63 declared steps, on steps below 1, can pass: its count starts again from the other end. So it can come out as a small size, as none, with which a close takes everything, or as one below zero, which stops the run as well. On steps of 0.01, for example, `qty = 184467440737095552` trades 33.84 units; there 1.16.0 stopped the run in an entry, with `strategy_value_invalid`, and left a plain order and a close out. It took a plain order of 2,000,000,000,000 units.
- Changed: at a price below zero `strategy.default_entry_qty` puts the price on its tick like every price of the chart, and divides the money by what one unit costs there, a commission per contract included. 1.16.0 worked out the answer for the price without its sign and turned the sign afterwards.
- Fixed: `strategy.default_entry_qty` answers `na` where the size is too large for a double, such as 1e307 in cash at a price of 0.01; 1.16.0 stopped the run there with `engine_command_value_invalid`.
- Changed: a finite price of `strategy.entry` or `strategy.order` that is too large to count in ticks no longer stops the run with `strategy_value_invalid`. Like any huge price it is held at the end of the count's range (#1746).
- Fixed: an exit whose level is too far away to count in ticks never closes the lot: a long lot's limit or a short lot's stop far below zero, given as a price or as `profit` or `loss`, a trail with a huge `trail_offset`, and a short lot's trail whose start is far below zero (#1746).
- Changed: with a margin on one side only, a script's order that opens on the side at 0 is refused whole, whatever its size and price, when the symbol's minimum move is an even number. An order that turns the position onto that side is refused, too, and the old position stays; one that at its call only cuts the other side is taken as before. A plain order that cuts a position on the side at 0 is refused as well, while a close still shuts it. An entry that a limit on the position has left with a size below zero still adds to that side. Nothing changes with both margins at 0, with an equity at or below zero, with an odd minimum move, for a symbol that gives only its tick, or in native programs (#1695). A market whose step grows with its price needs its table (`strategy_set_syminfo_tick_table`): it goes by the lowest step of its table, counted in that step's own last decimal place, and without the table by the declared minimum move.
- Changed: Pine orders sized by cash or by a share of equity take the price, equity and exchange rate of the call and keep that size until they fill. A stop's sizing price includes its slippage.
- Native hosts without a declared quantity step can import and close very large positions, for example 1e16 units. While a book counts in units above 0.00000001, an explicit size that is no whole number of them is refused and the position stays as it was. A close that names at least what is held closes it all the same.
- 2.0.0, breaking for native hosts: where the declared `quantity_grid` is no whole number of 0.00000001, for example a finer one, the units that an order names must be a whole number of both. Any other size is refused at the call with `OffGrid` (C: `PF_NATIVE_REJECT_OFF_GRID`); 1.16.0 took every multiple of the grid.
- Changed for native hosts: an order of the other side that the program answers as a close of all that stands against it closes an odd size between two steps too; 1.16.0 refused it at the fill (`InvalidTerms`) and held the rest.
- Fixed: a native close of everything could be rejected when a very small first lot was lost in the rounding of the position size. It now takes every lot.
- Changed: in a Pine script, a close keeps the units that it had at its call. What a `strategy.order` just before it opens stays open; 1.16.0 closed that, too. When another order has taken the position before its turn, it opens a new position with the rest, named after the close order; 1.16.0 only closed. The close of a risk limit does the same: its position is named after the reason, for example `Close Position (Max Drawdown)`, and `strategy.close` and the `from_entry` of `strategy.exit` find it by that name (#1688).
- Changed: `strategy.entry` checks the allowed direction and the `pyramiding` limit at the call, and counts the market orders sent earlier in the same calculation as filled. So an entry behind an opposite one trades its own size plus that one's, and keeps this size when the first one is cancelled; 1.16.0 then traded its own size only. An entry that is not allowed can still reduce the opposite side.
- Fixed: with `process_orders_on_close`, a limit or stop entry is checked against `pyramiding` at its call, like an entry at market. 1.16.0 didn't check it there, so a script that calls such an entry on every bar could hold one trade more than `pyramiding` allows.
- Fixed: an entry or a plain order that still waits for its price doesn't count for `pyramiding`. 1.16.0 counted it, and an entry at market called beside it didn't trade.
- Changed: a limit or stop entry that turns the position keeps the size of its call, which is its own size and the units that stood against it then. Where the position has changed since, it can end with more or fewer units than its own. 1.16.0 took the size at the fill. With 4 units short at the call of a buy stop for 1 and 8 at its fill, the entry buys 5 and 3 stay short; 1.16.0 bought 9. And when a market entry has turned a short of 2 before it at the same opening, a buy stop for 2 still buys 4; 1.16.0 bought 2.
- Fixed: a limit or stop entry whose exit the script has called first, ahead of the entry's own call, trades when its price comes, also while a position on the other side is open. There 1.16.0 never traded it.
- Fixed: `strategy.close` leaves a limit or stop entry with its ID waiting. 1.16.0 took it away where a trade of that ID was open.
- Fixed: an exit for a part takes this part of each of its trades, with `from_entry` and without: `qty = 1` one unit of every trade, `qty_percent = 50` a half of every one. 1.16.0 took a `qty` once for all of them, and with `qty_percent` it could close two trades whole.
- Fixed: with `close_entries_rule = "ANY"` and trades of several entries open, an exit for a share of one entry closes that share. 1.16.0 closed the whole trade.
- Fixed: an exit that has traded on a trade is done with it, however often the script calls it again. 1.16.0 closed the rest as well where it was no larger than the exit's units: an exit without `from_entry` for 1 unit on every bar sold both units of a trade of 2, one after the other.
- Fixed: with `close_entries_rule = "ANY"` the same holds for `strategy.close`: a call for a part trades once on each trade, and the same call on later bars does nothing there. 1.16.0 closed a half, then a half of the rest, and so on. To leave in several parts, give each part a close call or an exit of its own.
- Fixed: units that an exit holds are not free for a later one. Where an exit covers the whole trade, a second exit for this trade does nothing, also if its price comes first. 1.16.0 let the second one close the trade where one of the two named a `from_entry` and the other did not.
- Fixed: an exit without `from_entry` works from the moment its trade opens, also in that same bar, and also when it is sent together with two or more new entries. 1.16.0 let it wait for the next bar, and with several new entries it lost the call.
- Fixed: an exit whose price is met already where its entry trades closes there, at the entry's price. 1.16.0 booked the exit's own level: bought at a limit of 98.15 with a stop at 99.44, it sold at 99.44, a price that the bar did not have there.
- Fixed: an exit that the script calls on every bar while its entry waits trades at the level of its last call. 1.16.0 could take the level of the call before.
- Fixed: with `process_orders_on_close`, an exit whose price is met trades at the close also where the script has called an entry with the same ID behind it, and closes the new trade with the old one. 1.16.0 left the exit out at that close.
- Fixed: when an exit closes the whole position, its call has ended, also where an entry opens a new trade at the same price. That trade has no exit until the script calls it again. 1.16.0 closed the new trade with the old call.
- Fixed: with `close_entries_rule = "FIFO"` a close is for the units that are held at its call. The trade of an entry at market in the same calculation stays, also where the script has called that entry first. There 1.16.0 closed it, too, with `process_orders_on_close`, and at the next opening where the close named a `qty` larger than what was held.
- Fixed: with `close_entries_rule = "ANY"` a close of an entry, or of everything, also closes a trade of that entry that opens at the same price, whichever of the two the script called first. 1.16.0 left the new trade open.
- Fixed: with `close_entries_rule = "FIFO"` the oldest trade is the one that closes, also where an exit trades at the very opening at which two entries have come in. 1.16.0 listed the trade that the exit names as closed there.
- Fixed: a script that calls the same close twice in one calculation, behind an entry on the held side, closes only as many units as that entry adds, and the entry trades. With 4 units held, an entry for 2 and `strategy.close_all()` twice, 2 units are closed and 4 stay; 1.16.0 closed the 4 and dropped the entry. A single call closes what is held.
- Fixed: with `close_entries_rule = "ANY"`, a script that closes a part of one entry with `strategy.close` and then reduces the position with `strategy.order` in the same calculation can leave the exit of another entry at rest until it calls that exit again, as a chart platform does; 1.16.0 let the exit trade on the next bar. A script that calls its exits on every bar has it back one bar later.
- Changed: when several orders of a script are due at one price, the buys trade first and then the sells, on each side the market orders before the reached stops; after them come the limits, one by one, again the buys first. Among stops and among limits the level that is harder to reach goes first (the higher buy stop, the lower sell stop, the lower buy limit, the higher sell limit), among stop-limits with one limit the one with the harder stop, then the order of the calls. 1.16.0 went by the order of the calls, except in some forms, so a limit that waited before a market order was sent could trade before it at the next open.
- Fixed: when one rise or fall of a bar reaches several waiting entries of a script, the trade that the price reaches first is the older one, and a later close takes it first. With a buy stop at 105 and one at 103 that was sent on a later bar, a bar that rises through both opens the trade at 103 first; 1.16.0 had the trade at 105 as the older one.
- Fixed: a stop entry of a script trades on the bar that reaches it also when another entry has opened and closed a position on that bar. In a script that calculates once a bar, 1.16.0 let it wait for its price from the next bar on. With buy stops at 102 and 106 and a target at 104 for the first one, a bar that rises from 100 to 108 buys at 106, too; 1.16.0 bought on a later bar or not at all.
- Changed: every entry and plain order of a script is checked against the account by one rule: at its call, and again when it trades at market, at an opening price or as a stop. What the account can't pay there is refused whole. An entry that would turn a position only closes it when the money is short at its call; when it is short at the fill, nothing trades and the old position stays. An entry behind an opposite one of the same calculation needs the money for both sizes. 1.16.0 had this check for some forms only: an entry of 99% of equity could open behind a gap and lose a part to a margin call, and two opposite entries of one calculation could both trade.
- Changed: when the account is below zero, a `strategy.order` call that it cannot pay for is refused, and a waiting order with the same ID stays. 1.16.0 took the new call in its place (#1729).
- Changed: a second call of a waiting entry or plain order that comes to no units takes the waiting order away, for example with a budget of 0, or an entry in a direction that isn't allowed or beyond `pyramiding` when it has nothing to close; 1.16.0 left it waiting. When the call is refused for want of money alone or by a risk limit, the waiting order stays if function, kind of price and group are the same.
- Changed: when an exit with `from_entry` fills and no lot of that entry is left, a general exit with the same ID can end too and may not cover later entries. A partial fill under a reused ID can also change what another exit can close. An entry or a plain order that takes units from a trade uses its own ID up there, as an exit does: an exit with that ID gets nothing from this trade any more. Use different IDs for independent exits.
- Fixed: when an exit's fixed stop and its trailing stop stand at the same tick, the trade shows the comment of the stop that was nearer before rounding, and the fixed stop's comment when the two were equal (#1732).
- Changed: a C++ host that calls `strategy_close` again with the same call-site token, or without one, updates one close, even if the entry name changes. With `close_entries_rule = "FIFO"`, `strategy_close("A")` and `strategy_close("B")` in one calculation close only what the second one asks for; 1.16.0 traded both, unless orders fill on the close. Give every close a token of its own, counted from 1: a call without one is the same close as token 1. Under `close_entries_rule = "ANY"` a token closes its part of an entry once, and an entry of the same name that comes in while the first is still open loses the same parts as it opens: give it another name. `strategy_close_all()` takes an optional comment that reaches the closed trades.
- Changed: in a Pine script a market order is in no group. Its fill does not cancel or lower the orders that name the same group, and their fills don't affect it. Use a limit or a stop where you need the group. In a native program a market order is still a member of its group.
- Fixed: when one opening reaches a `strategy.entry` and a `strategy.order` of one group with `strategy.oca.cancel`, the first one cancels the other; 1.16.0 let both trade. When it reaches several stops of one side in a group with `strategy.oca.reduce`, each trades its whole size; 1.16.0 lowered the later ones.
- 2.0.0, breaking for native C++ hosts: the functions that settle a trade or a turn directly are removed: `settle_native_execution_at` with its scoped and selected forms, and `settle_native_reversal_at_v1`. Send the order with `submit` (a turn is a `native_order::ReverseTo` with the target position), or trade at the present price with `execute_current`. The functions that only ask what a settlement would do (`inspect_native_...`, `project_native_...`) stay.
- 2.0.0, breaking for native C++ hosts: with them go `settle_with_context` with its scoped and selected forms, `settle_with_membership`, `inspect_with_membership`, `project_with_membership`, `settle_source_staged_execution`, `settle_reversal_with_lifecycle_v1`, both `preview_native_settlement_commit`, the protected `validate_native_settlement_book`, `allocate_native_settlement_closes` and `stage_native_settlement`, and `execution::LifecycleIntent`, `LifecycleEffects`, `LifecycleBatch` and `PendingRemoval`. Ask `inspect_current_execution` for the readiness and the account behind a trade at the present price. `execution::Status::InvalidLifecycle` keeps its number.
- Changed for native C++ hosts: a question about a settlement (`inspect_native_...`, `project_native_...`) answers what the trade would do. A book counts in units of 0.00000001, so a question for 0.123456789 answers for 0.12345678. For a very large size it counts in the unit that the book would take for the order, and leaves the book as it is. A size that no unit counts, such as one below 0.00000001, returns `UnrepresentableQuantity`, and so does one that is no whole number of steps, on a host built on `PineStrategyHost` with a declared quantity step. 1.16.0 answered as if such a size could be traded, unless a `double` can't hold its sum with the open lots. A reduction is cut to what is held, however much it names, as in 1.16.0.
- Changed: outside a run, a native host's position and its questions add lots up as inside a run. Lots of 0.1 and 0.2 make 0.3; 1.16.0 gave 0.30000000000000004.
- Changed for C++ hosts: the size of the position, its average price and its open fees come from the account. A lot that a program changes by hand in the engine's list (`pyramid_entries_`) no longer moves them; 1.16.0 added the lots up anew at each fill.
- Changed for native C++ hosts: the protected `BacktestEngine::quote_execution_commissions` has other arguments and returns one fee with the number of units it is for, no longer a list of shares. `order_action::order_fee` shares it out among the lots of the order, as the engine does.
- Changed: in a Pine run an order sent by a live calculation trades in the next update, before the strategy calculates again. A market order trades at the first point of that update's way: at the new high or low that the bar has made since, with both at the one farther from the price it was sent at, with neither at the update's own price. The end of a bar is such an update too: what the calculation at the bar's last update has sent, and a margin call that waits, trade there at the closing price, before the closing calculation. What the closing calculation sends trades at the next bar's open. Only a waiting margin call and a close with `immediately = true` trade right after the calculation, at its price.
- Added: C++ hosts can use the engine's own order walk, `order_machine::Run`, and the size helpers `whole_steps` and `step_units`. Save `Run::Kept` together with the book and the account. Take the account's cuts after each settlement with `Account::closed()`, or give `booked()` a receiver for them. `Run::way` goes to a price with a halt at each level on the way, and the host hears of the fills of one halt before the next has its turn. With `When::host_looks` the host looks at each price of a bar itself, and the run asks it ahead of every look and every way.
- Changed: `strategy.close` and `strategy.close_all` with `immediately = true` now trade right after the calculation that calls them. Inside that calculation `strategy.closedtrades`, the position and the profit still show the state before the close, and the next calculation shows it closed. 1.16.0 booked the close inside the calculation. With `process_orders_on_close` the same goes for a plain `strategy.close_all`, for a plain `strategy.close` of the whole position with `close_entries_rule = "FIFO"`, and in some runs for an exit of a short position whose price the bar's close has reached: 1.16.0 booked those inside the calculation too.
- Changed: a script that calls more than one close in one calculation can keep a position. With 3 units of "A" and 4 of "B" held, `strategy.close("A")` closes the 3, and a `strategy.close_all()` behind it closes nothing more, or with `close_entries_rule = "ANY"` 1 of "B". With `"ANY"` such a close stays at work until no trade is left: it closes at once what an entry opens in the meantime. A later `strategy.cancel()`, or a `strategy.exit()` that reaches the open entry, can let it close the rest. A second close for the same lots can also take back the first. 1.16.0 closed all. Use one of them.
- Changed: with `calc_on_order_fills` a script calculates once at a bar's open, high or low when orders have filled since its last calculation, however many they are; what fills behind the later of the two extremes is seen in the calculation at the close. With the bar magnifier the same goes for each smaller bar. 1.16.0 calculated after each fill, except inside one exit bracket. Two stops reached on the same rise now give one calculation, which sees both fills.
- Changed: a Pine script's orders start at the run's trade start time exactly; 1.16.0 already accepted them on the chart bar before it.
- Changed: in a run over a chosen range, orders that the script gives on the bars before the range are dropped at its first open. 1.16.0 placed the ones of the last bar before it there.

### Prices, limits and trails

- Changed: zero and negative prices now work on live input as in a backtest, in the warmup and in the feed of `pineforge-live` as well: in a Pine script always, in a native run with `BatchStructuralBars`. 1.16.0 refused them there.
- Fixed: a bar without volume is taken in every file and in every kind of run, and the script reads `na`. In 1.16.0 a live run refused it in the warmup and in the feed, and the chart's own CSV could not leave the volume empty, while the CSV of another symbol could. An empty cell, `NaN` or no `volume` column says that there is none; in a live feed it is `null`, or no `v` at all. When no bar of the chart has a volume, the report of `pineforge-run` and `run_json.py` says so in `/diagnostics/notes`.
- Fixed: a live run on trades takes a trade without a quantity, and the script reads `na` for the volume of its bar, as over history. Through the library the quantity is NaN, in a `pineforge-live` feed it is `null`, or no `qty` at all. `pineforge-live` also takes a `qty` of zero. 1.16.0 refused all of these.
- Fixed: the warmup of a live run can begin before 1970, as a run over history can. 1.16.0 refused such a bar.
- Changed: with `BatchStructuralBars` the finer feed of a native run takes zero and negative prices as well; 1.16.0 refused them there. Without it such a bar is still refused, and the text names the bar and the price (`bar[3].low must be positive`); 1.16.0 blamed the volume.
- Changed: a native order with an explicit quantity can open at a zero or negative price, and an order may name levels below zero: a limit, a stop, both prices of a stop limit, the start of a trail and its seeded best price, these two also at 0. 1.16.0 refused both, the levels with `InvalidTrigger`; a distance still can't be below zero. Such an opening is not asked for money, nor is its fee, whatever the account holds.
- Fixed: in a Pine run, an entry or a plain order for a number of units trades at a price of zero or below, too, whether the number comes from its `qty` or from the script's default size (`strategy.fixed`); 1.16.0 opened nothing there.
- Fixed: a stop order at a price of exactly 0 fills; 1.16.0 never filled it. A native program's stop at 0 that the price falls or rises through fills at 0 and hides no other order. In a Pine script it fills at the next waiting order's price on the way, behind that order, or at the end of the move, behind a margin call found there. Where the move ends at the close of a bar it waits for the next opening, unless orders fill on the close. A bar that opens beyond it fills it at the open.
- Changed: prices between ticks are kept as they are, while the levels of Pine orders are tested and booked on ticks, so a fill can differ in the last digit. When a symbol declares no price scale, the engine infers one. Declare the price scale and the minimum move when two stops are very close.
- Fixed: where a tick is several price steps, such as 0.05 with a price scale of 100, a price in a script is the number of its steps times one step; 1.16.0 took the number of its ticks times the tick. So 100.05 reads 100.05, no longer 100.05000000000001. A trade's profit, its run-up and its drawdown follow. Native runs keep their prices.
- Changed: below zero, a limit or stop that lies between two ticks now stands on the lower tick if a rising price reaches it and on the upper one if a falling price does; 1.16.0 took the other tick. With a tick of 1, a sell limit at -18.4 now trades at -19 and a buy limit there at -18. Levels above zero don't move. This concerns Pine runs, and native ones whose `price_grid` is `QuantizeFillsAndTriggers`.
- Fixed: in a Pine run on a symbol whose minimum move is several price units (`minmove` above 1), a price of the chart goes to its nearest price unit first and then to its nearest tick; 1.16.0 rounded once. With a price scale of 8 and a minimum move of 2, a market order at an opening of 1.100 now trades at 1.25; 1.16.0 traded it at 1.00. The same count tells whether a high or a low reaches an order, and it goes into default sizes, the open profit and a trade's run-up and drawdown. Only an even minimum move makes a difference.
- Fixed: in a Pine run, a price of the chart below zero that lies exactly halfway between two price units goes to the one farther from zero; 1.16.0 took the nearer one. With a price scale of 1000 a low of -0.0075 now counts on -0.008; 1.16.0 counted it on -0.007. A symbol that declares neither a price scale nor a minimum move keeps the old count. `math.round_to_mintick()` takes a price halfway between two ticks away from zero on every symbol. Prices above zero don't move.
- Fixed: `round_to_mintick()` of a Pine host, as C++ files of an earlier converter call it, takes a price on a half tick away from zero also where the division by the tick falls a last bit short of the half. With a tick of 0.01, 2.005 gives 2.01; 1.16.0 gave 2.00. Newly converted scripts count so themselves.
- Changed: `backtest_fill_limits_assumption` applies to every Pine limit: entries, exits and stop-limits, also those placed after a fill, and in a live run as in a backtest. Live, 1.16.0 counted it only for an entry whose limit lies on a tick; exits, plain orders, stop-limits and limits between two ticks filled at the first touch. A limit fills at its own price when the price moves exactly the required distance, and can fill at a better price beyond it or at an open. With the bar magnifier it counts as well; there 1.16.0 filled a limit at the first touch and printed a warning.
- Fixed: on live input, a limit of a script fills at the market's price where a bar opens beyond it, and at the first update after it was sent if that one is at its price or beyond, as in a backtest; 1.16.0 filled it at its own price. With the market at 100, an exit with a limit at 80 sold at 80; a sell limit at 104 sold at 104 in a bar that opened at 105. A limit that has waited through an update and is passed by a later one still fills at its own price.
- Fixed: a limit order that a script sends in the middle of a bar (`calc_on_order_fills` or `calc_on_every_history_tick`), at a level that the price there has already gone beyond, fills at that price. 1.16.0 booked it at its own level: a buy limit of 111, sent at an open of 110, now fills at 110.
- Changed: on live input, a stop-limit of a script whose stop has been reached waits like every other limit and fills at its limit price when a later update passes it; 1.16.0 gave it the price of that update when it was better.
- Changed: on live input, the exits of a script's new trade are looked at first at the end of the move that opened it; 1.16.0 looked at them first at the next update. A stop that this move has already passed now closes the trade at once.
- Added: `backtest_fill_limits_assumption` can be overridden like `slippage`, in a backtest and in a live run (`StrategyOverrides::backtest_fill_limits_assumption` for a C++ strategy). 1.16.0 took this override in `pineforge-live` only. What the strategy refuses, for example a number below 0, stops the run with its message.
- Fixed: a live run of a compiled strategy without a receipt keeps the strategy's own `backtest_fill_limits_assumption`. 1.16.0 ran it with 0, so limit orders filled at the first touch.
- Changed: `pineforge-live` refuses a compiled strategy that wasn't built with this version's engine and can't report its `backtest_fill_limits_assumption`. 1.16.0 took 0 and printed a notice. Compile the strategy again, or give the number: `--override backtest_fill_limits_assumption=N`.
- Changed: a trail whose `trail_points` come to 0 ticks starts at its entry's price, so on a new trade it starts at once; 1.16.0 treated the distance as missing. The full distance is added to the booked entry price before the start is put on a tick, so a borderline trail can start a tick earlier or later.
- Changed: a missing `trail_offset` counts as zero, a negative one puts the stop beyond the best price, and a part of a tick is dropped. A trail with offset zero can fill on a touch, also when it starts.
- Changed: in `strategy.exit`, a `profit` or `loss` distance of zero or below is taken as given; 1.16.0 left that side out.
- Changed: with several entries open, each has its own exit: `profit`, `loss` and `trail_points` count from that entry's own price, and each trail keeps its own best price. 1.16.0 ran one trail for each call, over all the entries it covered, and counted `profit` and `loss` from the average price when the call also gave a level, a trail, a `qty` or only part of the position, or with the bar magnifier on, or, in a call without `from_entry`, with `calc_on_order_fills`.
- Changed: exits that share an `oca_name` lower each other by the units sold, and a trail that has not started is left alone. In 1.16.0 the fill of one exit could cancel the others' orders until the script called them again.
- Changed: when the orders of an `oca_name` group have taken all the units of a `strategy.exit` and it has units again, through a call with something new or a better price of its trail, the group's next fill lowers it like any other exit; 1.16.0 left it all its units. The same call once more leaves it lowered. It gets all its units again when the script calls another exit for the same trade or cancels an order, and when its trail finds a better price.
- Changed: a `strategy.exit` whose prices are all `na` never trades but holds its units against later exits: with `strategy.exit("A", "L", qty_percent = 50, limit = na)` and then `strategy.exit("B", "L", stop = 95)`, B closes half of the position. In 1.16.0 A held nothing, and B closed everything; such an exit also closed the trade that it was sent with, at the same opening and the same price. If an exit should hold nothing before it has a price, call it only then. The same goes for the exit without any price argument in a C++ file written by 1.16.0's converter. For C++ callers: `strategy_exit_cancel_bracket` takes `qty_percent` and `qty` at its end. Without a size, as in those files, it holds the whole lot.
- Changed: in a Pine run the price where a trail starts is a point of its own. Orders can fill there and the account is checked there, before the bar's next high or low. A high or low that goes no farther than that start brings the trails no new price.
- Changed: an infinite order level no longer stops the run or the exit: in 1.16.0 a Pine script stopped the run on an infinite level in `strategy.entry` or `strategy.order`, or on an infinite `limit`, `profit`, `loss`, `trail_price` or `trail_offset` in `strategy.exit`, and only an infinite `stop` or `trail_points` left that exit order without effect. In `strategy.exit`, plus infinity counts as a level already reached and minus infinity as one left out; where the symbol's minimum move is several price steps, it can be the other way round, as with 0.25 and prices to 0.01. An infinite `profit` sells at the next opportunity and an infinite `loss` sets no stop. In `strategy.entry` and `strategy.order`, an infinite level is left out.
- Changed: an empty comment on one leg of an exit falls back to the exit's common comment, then to its ID. The report sink writes the same text, so refresh stored byte counts.
- 2.0.0, breaking for C++ callers: `compat::pine::kernel_trail_stop_level` is removed. Read the working stop instead.
- Changed for C++ programs: `ta::pivot_point_levels(method, high, low, close)` stops for the methods Woodie and DM, which need opening prices, and names the two forms that take them: `pivot_point_levels(method, open, high, low, close, next_open)` and the class `ta::PivotPointLevels`. 1.16.0 worked these two out without an opening price.
- Changed: with a price table installed, `syminfo.mintick` and `math.round_to_mintick()` use the declared tick at every price; in 1.16.0 both followed the price.

### Margin calls

- Changed: margin is checked at prices below zero too, in a Pine script and in a native program; 1.16.0 skipped the check there. A position that 1.16.0 kept at a negative price can now be sold. At a price of exactly 0 no margin call is made, as in 1.16.0.
- Changed: in a Pine script a margin call can open a position on the other side. If an earlier order at the same price already closed the position, the call still trades its full quantity; 1.16.0 only lowered or closed. In a native program a margin call still only closes, unless its run sets `NativeOrderRules::account_closes_wait`.
- Changed: in a Pine script, where the symbol's quantity step is larger than one unit, a margin call for less than one step closes the whole position; 1.16.0 made no call there. With a step of one unit or less such a call still takes one whole unit.
- Changed: in a Pine run a margin call on a very large position can leave the last quantity step for the next call: from about 67 million units on where a step is a fraction of a unit, and from about 23 billion units on where it is one whole unit. 1.16.0 closed all of it at once. With a step finer than 0.0001 nothing changes.
- 2.0.0, breaking for native hosts: C++ hosts, like C hosts, can no longer choose when margin is checked, which equity and which liquidation price it uses, or a least size for a call. They still name the opening rates, the maintenance rates, the multiple of the call (`margin_call_multiple`) and the name and comment of its order (`liquidation_label`, `liquidation_comment`). New beside them are `margin_call_covers_cost` and, in `NativeRunSpec::order_rules`, the ways in which a script's margin call differs, each off by default.
- 2.0.0, breaking for C++ hosts: `PineStrategyHost::set_margin_call_enabled` and `margin_call_enabled` are removed, with the field `margin_call_enabled_` behind them. A margin rate of zero for a side stops its margin calls, and also its money check at entry. To limit entries without margin calls, use `NativeMarginModel` with an opening fraction and no maintenance fraction.
- Added for native hosts: a side can have no margin at all. Give it an initial fraction of 0 and a maintenance of 0 in `NativeMarginModel` (in C `margin_initial_long` and `margin_maintenance_long` with `margin_has_maintenance_long`, and the same for `short`): no money is asked for its openings and no margin call comes, as with `margin_long = 0` in a script. 1.16.0 refused a maintenance of 0. A side with an initial fraction of 0 that names no maintenance is still refused.
- Changed: in a Pine strategy, a negative margin rate for a side is still accepted, but opening orders on that side can be refused while the equity is below zero; 1.16.0 skipped the money check. A rate that is not a number counts as not given, so the symbol's rate or 100 percent applies; 1.16.0 skipped the check for it too. A native program gets an error for both, as before.
- Changed: once a Pine run reaches its daily loss, drawdown, daily filled order or losing days limit, a waiting margin call no longer fills and no new one is made while the limit holds. Every look at which money is missing then, or at which a call found after a trade still waits, takes the next number all the same, so the next `Margin call <n>` in the list of orders can have a higher number. With `close_entries_rule = "ANY"` a margin call that falls due in that time also keeps its units of each lot, without an order. A margin call already trading in that round still fills, and so does one that waits when the last losing day ends, except with `"ANY"`.
- Changed: `strategy.margin_liquidation_price` shows the price at which equity equals the required margin, on a whole tick: rounded down for a long position and up for a short one. A level that lies on a tick is shown as it is; the margin call itself comes one tick later. The value uses the same position size as the margin check, so several fractional lots no longer move it by a tick. A native host still reads the exact level.
- Fixed: `margin_long = 100` or `margin_short = 100` written in C++ settings (`PineStrategyConfig`) counts as set; in 1.16.0 the symbol's own rate, given with `strategy_set_syminfo_metadata`, replaced it.
- Changed: with `close_entries_rule = "ANY"`, when a margin call is due at a bar's close and the script closes a lot there without cancelling its orders, the call keeps its units of that lot, and the close gets at most the rest.
- Changed: with `close_entries_rule = "ANY"`, when the script also calls `strategy.cancel_all()` there, the units of the close count first, and the new margin call gets at most the rest.
- Changed: when an order fills while a margin call waits and money is missing at that fill, a new margin call replaces the waiting one. It has the next number and a new place in the queue, and the script's exits are treated as at any new margin call.

### Risk limits

- Changed: within one run, a later call can only tighten a Pine risk limit, not loosen it; a host can reset the limits between runs. A cash limit and a percent limit of the same kind both apply, and the one reached first closes the position.
- Changed: `strategy.risk.max_cons_loss_days` with a count below one stops the run; leave it out for no limit. With a missing count (`na`) nothing trades; 1.16.0 ran on without the limit. Plus infinity means no limit for a drawdown and for a daily loss, in cash and in percent; 1.16.0 stopped the run.
- Changed: `strategy.risk.max_intraday_filled_orders(na)` counts as one order a day; 1.16.0 read it as no limit.
- 2.0.0, breaking for Pine scripts: `strategy.risk.max_position_size(na)` stops the run; 1.16.0 ran it. Pass a number or leave the call out.
- 2.0.0, breaking for Pine scripts: `strategy.risk.max_drawdown`, `strategy.risk.max_intraday_filled_orders`, `strategy.risk.max_intraday_loss` and `strategy.risk.max_position_size` with 0 or a negative number stop the run; 1.16.0 ran it without that limit. Pass a positive number or leave the call out.
- Changed: when a drawdown, daily loss or daily filled order limit closes the position, the script's waiting orders stay. They can still trade and open a position; 1.16.0 cancelled them at the drawdown and the daily loss, and after the daily filled order limit it let none of them trade for the rest of the day.
- Changed: while a risk limit blocks new orders, a `strategy.entry` or `strategy.order` call still takes the waiting order with the same ID away. That order stays as it was only if both calls are of the same function, kind of price and group, and the new one is a `strategy.order` with units or a `strategy.entry` against an open position on the other side. After the daily filled order limit 1.16.0 left the waiting order alone in every case.
- Changed: when several of these limits are reached at one price, a single order closes the position, and its name is that of the limit reached last. By one fill they count in the order daily loss, drawdown, daily filled orders. The limit on losing days sends a close of its own, also while the close of another limit still waits: both trade at the same opening, and the second one opens a position on the other side.
- Fixed: the close that a risk limit sends keeps the units it was made for. If another order filled before its turn, at the close of a chart bar with the bar magnifier or at a print of a live run, it closed those units too (#1689). It is made at the next look at the account: when a close with `immediately = true` has brought the limit, it trades with the other orders on that close under `process_orders_on_close`. If nothing is held at that look, none is made, and a position that opens at the same close stays.
- Changed: when the first fill at a price reaches a risk limit, an exit that trades at the same price keeps the units of its order, also when that fill has cut its trade. It can close the rest and open a position on the other side, which the limit's order then closes.
- Fixed: the day of `strategy.risk.max_intraday_filled_orders`, `strategy.risk.max_intraday_loss` and `strategy.risk.max_cons_loss_days` begins with each bar on which `session.isfirstbar` is true. On a chart with extended hours that is the first early bar; it began at the regular opening (#1733).
- Changed: `strategy_pending_order_fill_qty`, and `derived.fill_qty` of `run_strategy.py --dump-book`, report the units that a waiting order opens after the market orders and closes that trade before it, whatever price is asked: an order has its size from its call. For a `strategy.order` against the position that is what is left once the position is closed, and 0 when the order only closes; 1.16.0 gave all the units that such an order trades. Those are the `qty` of `strategy_pending_order_get`. No fill changes (#1749).
- Fixed: the trail of a `strategy.exit` that is called while a `strategy.risk` limit holds starts and moves like that of any other exit (#1715).
- Fixed: when a strategy's own sale at a bar's close reaches `strategy.risk.max_drawdown`, the account now sells the units held then at the next open, also when that open is in the same session and an older market order trades first. 1.16.0 sold them one bar earlier, at the close, and left out the account's order.
- Changed: when a fill on the way between two corners of a bar reaches `strategy.risk.max_drawdown`, the position closes where the price next turns or the bar ends: at the high, the low or the close. 1.16.0 closed it at the price of that fill.
- Changed: `strategy.risk.max_position_size` is checked when the script calls an entry. Entries that wait under other IDs don't count, so several of them together can open more than the limit: two entries of 6 units under a limit of 10 can open 12. 1.16.0 cut an entry to the limit when it traded.
- Changed: with `strategy.risk.max_position_size`, an entry on a side that already holds more than the limit now brings the position back to it, also when it asks for 0 units. This closes no trade: the entry opens a trade of its own side with a size below zero, for example a long trade of -2 units, and the trades already open stay as they are. A commission in percent or per contract is paid back for such units, at the entry and at the exit; without one the list of trades shows 0. It does nothing when `pyramiding` is full or `strategy.risk.allow_entry_in` bars its side. A limit or stop entry called again under its ID now counts the units of its own waiting order: with a limit of 10, a second call for 10 removes the waiting order, and a third places it again. They count as they were called, also when a fill in the same `strategy.oca.reduce` group has taken some of them since (#1703).
- Changed: `strategy.risk.max_position_size` counts its units in the steps that the symbol declares, up to 2^63 of them. On steps below 1 a limit too large for that count starts again from the other end: it can come out as 0, and then no entry opens anything, or below zero. So don't write a huge number where you want no limit, as you could in 1.16.0; leave the call out.
- Changed: `strategy.exit` on an open trade with a size below zero sells all of its units with their sign, also when it asks for a part of them. On a long trade of -2 units the position grows by 2: by default the oldest open trade takes them, and with `close_entries_rule = "ANY"` the trade itself ends. `strategy.close` of its ID does nothing by default and ends it with `"ANY"`. In a `strategy.oca.reduce` group a fill of -2 units adds 2 to each of the other orders on its side that still have units (#1703).

### Calls that now stop a run

- 2.0.0, breaking for Pine scripts: a second call of a waiting entry or order with the same ID in the other direction stops the run with `RE10028`; in 1.16.0 the order could change sides. Cancel the first order or use another ID.
- 2.0.0, breaking for Pine scripts: a negative size of at least one quantity step in `strategy.entry` or `strategy.order`, or in `strategy.close` with `close_entries_rule = "ANY"`, stops the run with `RE10024`. Pass positive units, also when you close a short. In `strategy.exit`, and in a close with `"FIFO"`, a negative size loses its sign.
- 2.0.0, breaking for Pine scripts: a default size that is worked out from money, an amount of cash or a share of equity, stops the run with `RE10024` when it comes out at least one quantity step below zero. At a price below zero it mostly does; a share of equity stops it there also where the price and a commission per contract add up to exactly 0. At a price above zero it does where a commission per order is larger than the share of equity. In all these cases 1.16.0 ran on and opened nothing. With an equity of exactly 0 a commission per order leaves a size below zero at a price above zero, and the call ends the script, as for any other equity. Give such an order a `qty`. At a price of exactly 0 such a size is nothing and the script goes on, as in 1.16.0. A share of equity can also come out above zero at a price below zero: with a commission per contract that is larger than the price without its sign, or with one per order that is larger than the share. Then the order trades; 1.16.0 opened nothing there.
- 2.0.0, breaking for Pine scripts: with both margins at 0 and a share of equity as the default size, an entry or a plain order without a `qty`, and `strategy.default_entry_qty`, stop the run with `RE10141` when the equity is below zero and the share makes at least one quantity step; 1.16.0 ran on, opened nothing and answered 0. Give such an order a `qty`, and don't ask for the default size while `strategy.equity` is below zero.
- 2.0.0, breaking for Pine scripts: an empty ID stops the run, with `RE10131` in `strategy.entry`, `RE10129` in `strategy.order` and `RE10130` in `strategy.exit`; 1.16.0 ran it. Give every order an ID.
- 2.0.0, breaking for Pine scripts: a `qty_percent` of 0 or less, or above 100, in `strategy.exit` or `strategy.close` stops the run with `RE10025` when the call names no size; 1.16.0 ran it. Pass a percentage above 0 and up to 100, or leave the argument out to close everything the call covers (#1712).
- Changed: the stop on a `qty_percent` names its rule in the failure arguments: `must_not_exceed_100` above 100, `must_be_positive` at 0 or less. `pine_string_error` has two more reasons for `str.format`: `format_pattern_invalid` for a pattern that can't be read, and `format_argument_type` for an argument that doesn't fit the type of its placeholder.
- Fixed: when a cancel group had cut an exit and the script called `strategy.exit` again with another alert text, the exit kept the units that the group left it. It is now a new order with all its units at the back of the queue, as with another comment. The text that counts is the one that the order would carry: `alert_profit` for a limit, `alert_loss` for a stop, `alert_trailing` for a trail, otherwise `alert_message`. No trade and no list shows it. A call without an alert text behaves as before (#1742).
- 2.0.0, breaking for Pine scripts: a requested timeframe of more than one day written in minutes or in seconds, such as `"90000S"`, stops the run with `RE10061`, in `request.security_lower_tf()` as in `request.security()`; 1.16.0 ran it. Write `D`, `W` or `M` for a day or longer.
- Changed: when the equity is no finite number, an entry or a plain order whose default size is a percentage of equity stops the run with `RE10024` (#1712). Give such an order a `qty`, or send none while `na(strategy.equity)` is true.
- Changed: settings are fixed while a run is going. `strategy_set_input_checked` and `strategy_set_override_checked` return `PF_SETTINGS_UNSUPPORTED` then, and the calls without a status apply to the next run. Give every setting before the run starts.
- Changed: with price bands installed, a changed tick during a run can stop the run, and the bands no longer hide a tick that isn't valid. Set the tick before the run starts. Pine orders use the declared tick. In a native run an order that trades at once on the nearest tick, and the mark of a position still open at the end, take the tick of the price's band, as in 1.16.0.
- Changed: `strategy_request_abort`, called while a script calculates, counts behind that calculation. What the calculation has ordered for its own close (`process_orders_on_close`) still trades; 1.16.0 dropped it.
- Changed: a fill that can't be recorded ends the run with its own error text. Running out of room for live order names still ends it with `scratch_capacity_exceeded` and the resource `cohort_orders_live`.

### Report

- Added: the image's repository carries a page, `viewer/report.html`, that draws a run's `report.json` on your own computer, without a server: the equity curve and the list of trades.
- Fixed: a converted script's trade that closes at a price of exactly 0 has a profit of 0 in the report, long or short, as on a chart platform, and counts neither as a winner nor as a loser; 1.16.0 showed what it had made. `pf_report_t::net_profit`, the equity and all that the script reads keep that amount, and so do the trades beside a file of `--report-replay`.
- Fixed: on a bar whose close is exactly 0, `strategy.openprofit` is 0 and `strategy.equity` counts nothing of what is open, only the fees that the open lots have paid. 1.16.0 counted their full gain or loss there. No order and no margin call changes by it unless the script itself reads these values.
- Fixed: when a trade of a Pine run lowers an equity that is below zero already, the largest run-up percentage counts that step as a part of the low before it, as a chart platform's report does: from -100 to -150 it is 50%. 1.16.0 left it out. The run-up in money doesn't change, and accounts that stay above zero see no difference.
- Changed: when one entry of a Pine run is closed in several parts, each part's share of the fee is rounded to 10 significant digits. So are a trade's run-up and drawdown, which 1.16.0 didn't round; they are worked out for the smallest quantity of the symbol, or for one unit where none is declared, and taken as often as the trade holds it. JSON and replay results add gains and losses separately. The last digits of totals can differ from 1.16.0.
- Changed: in a Pine run, the profit of a trade in percent starts from the difference between its value at the entry and at the exit, or at the current price while it is open, and takes off the fee of the exit before that of the entry. The largest run-up and drawdown in percent, as a script reads them for open and closed trades, are those of the smallest quantity of the symbol, or of one unit where none is declared, and have its share of the entry fee in their base. 1.16.0 divided by the entry value alone, so with a fee they differ in more than the last digits; without one only the last digits can differ.
- Changed: a trade whose cost is negative keeps that sign in its return, run-up and drawdown percent, so its loss counts as run-up and its gain as drawdown. 1.16.0 gave 0 for all three.
- Fixed: the largest win and loss percentages now follow the sign of the return, even when a negative cost makes a money loss show a positive return. Each stays blank if no closed trade has that sign.
- Changed: `strategy.grossloss` and `strategy.grossloss_percent` used to show losses as negative numbers. They now show the same positive amounts as the report, including entry fees already paid on open lots. `strategy.avg_losing_trade` is positive too; `strategy.avg_losing_trade_percent` still reports the signed percentage.
- Changed: `strategy.avg_trade`, `strategy.avg_winning_trade`, `strategy.avg_losing_trade` and their `_percent` forms are `na` until such a trade has closed; 1.16.0 gave 0.
- Changed: `strategy.closedtrades` and `strategy.opentrades` read the first trade when the index is `na`; 1.16.0 gave `na`, 0 or an empty text. For a trade that doesn't exist `entry_time` and `exit_time` are now `na`, and a closed trade's `profit_percent` is 0; 1.16.0 gave 0 for the times and `na` for the percentage.
- Changed: in the report of a Pine run, buy and hold starts at the entry of trade number 1, invests only what fits in whole size steps, at least one, and ends at the last close on its tick; an entry below zero gives a size below zero. 1.16.0 invested all capital at the first open, as the report of a native run still does.
- Changed: in the report of a Pine run, groups without trades show zero average bars, and a group without a winning or a losing trade shows 0 average bars for it. Losses without wins show a zero win/loss ratio. The report of a native run still leaves such values empty.
- Changed: in the report of a Pine run, time in market is read after the orders at a bar's close have filled, so a bar at whose close a position opens counts, and one at whose close it closes doesn't. A test of 4,001 bars that is always in the market now shows 100 percent; 1.16.0 showed 99.975.
- Changed: in a Pine run a modeled fill carries the time of its chart bar, and `source_price_time_ms` in the execution receipt gives the time of the price that triggered it. A native program's trade still carries the time of its fill.
- Changed: in a live run, `strategy.opentrades.entry_time`, `strategy.closedtrades.entry_time` and `strategy.closedtrades.exit_time` give the opening time of the bar in which the order filled; 1.16.0 gave the time of the trade itself. The list of trades keeps the time of the trade. An order that fills on the bar's close has the time of the bar's last trade there; 1.16.0 gave the end of the bar.
- Changed: `strategy_last_bar_dual_entry_path` always returns zero. Read the fills to see which entry won.
- Changed: closed trades keep the order in which they closed, in the trade list and in `strategy.closedtrades`. 1.16.0 sorted the exits of one entry that closed on the same bar by the script's calls, and sorted them again when the script called one of them once more.
- Fixed: where one call closes lots of several entries, letters outside ASCII in the names of the entries, such as `买入`, `Köpa` or an emoji, now count by their UTF-16 units for the order in which the lots close. Names in ASCII keep their order.
- Changed: the live report values an open position at the bar's close, like the backtest report.
- Changed: every run may give the chart's last price (`report_terminal_quote_time_ms` and `report_terminal_quote_close`), on any chart timeframe, with or without finer bars, and a finished live run uses it, too. It prices a position that is still open at the end. Its time has to be the last bar's or one chart bar later, on a monthly chart the last bar's. 1.16.0 ignored it outside a run with the bar magnifier on a chart above one minute and below one day.
- Fixed: with `strategy_set_probe_suppress_tail_logic` on, the report of a chart that is joined from smaller bars has the rows of a position that is still open (`open_at_end`), as the report of a chart of whole bars has them. 1.16.0 left them out there.
- Changed for C++ hosts: a live report under `KernelRecordedAtHostMarks` gives a presenter whose `report_presenter_supports_non_full()` answers false the whole report at every read, as under the other policies; 1.16.0 gave it only the rows since the last read while the run was running.
- Changed: a trade's `entry_bar_index` and `exit_bar_index` count from the first bar of the chart period, so they can be lower than in 1.16.0 by the bars loaded before the chart starts.
- Changed: in a Pine run a fee is rounded per unit, also on a single fill, so fees and profit can differ from 1.16.0 in the last digits, and the all-trades totals can differ from long plus short in the last digits.
- Changed: in a Pine run `strategy.netprofit` and `strategy.equity` add up gains and losses apart, with the entry fees of the open lots among the losses; 1.16.0 kept one sum of both. The last digits can differ, and an order or a limit that lies exactly on that sum can fall on the other side.
- Changed: in the report of a Pine run, CAGR and Calmar use the closing mark of the position, also when the equity curve ends at a fill; 1.16.0 used the curve's last point.
- Changed: `strategy.opentrades.entry_comment()` and `strategy.closedtrades.entry_comment()` give the text that the trade list shows when the script gives no comment: the order's id or, for a close, its name there. In 1.16.0 the text was empty.
- Changed: `strategy_closed_trade_entry_comment` in C, `get_report_trade()` in C++ and the file of `pineforge-live run --trade-text` give that text, too, when a script gives an entry no comment, also for a lot that is still open at the end. In 1.16.0 it was empty.
- Fixed: `strategy.closedtrades.size()`, `strategy.opentrades.size()`, `strategy.opentrades.commission()` and `strategy.opentrades.profit_percent()` give 0 for a trade that doesn't exist. 1.16.0 gave `na`, so a script that asks for the last trade before there is one could stay without a single trade (#1784).
- Changed: a trade's numeric close cause follows what closed the lot, not the exit's name or comment.
- Changed: the local CSV's running profit (`Cumulative PnL`) counts earlier exits outside the shown range and takes off the entry fees already paid on what is left open.
- Changed: a run with a recorded range shows entries from midnight UTC of its first day, so rows can be added and later trades renumbered; 1.16.0 started at the report window.
- Changed: `scripts/run_strategy.py` writes a value of the trade list that rounds to zero as `0.000000`. Until now some of them were `-0.000000`, in 1.16.0 too.
- Changed: `run_strategy.py` prints the time spent in the engine apart from the total time.
- Fixed: the entry numbers of the long and short trades of a reversal are no longer swapped.
- Changed: a native C or C++ host's report fills `pf_report_t::input_tf_seconds` with the configured input timeframe in seconds; 1.16.0 left it at 0 there.
- Changed: a Pine run's report rebuilt from a sink sums the trades' rounded fee shares, so after a split close its money totals can differ from the account in the last digits.
- Changed: a price, fee, profit or report value too large for a double no longer stops a run. The run goes on with it, and the report shows it as missing: `null` in JSON and in a sink, `NaN` in the C and C++ report. In a Pine run a trade without a number for its profit still counts in the average returns, as 0, and the largest returns pass it over. 1.16.0 stopped with `engine_command_value_invalid` or `report_result_invalid`. An answer of a host's `closed_lot_excursion` that is not a number no longer ends the run either; that one value is then missing. In `pf_report_sink_summary_v1`, `nonfinite_t_field` stays in place and is always zero: the best and the worst trade are NaN when the profit of a closed trade is missing or too large for a double, and the drawdown when any profit or their running sum is (#1687). A price that a host's own resolver supplies must still be finite, and a size taken as a share of an equity too large for a double still stops the run.
- Changed for native hosts: when memory runs out while a run begins, the native state names `NativeFailureCode::Allocation`, before the first callback as well; 1.16.0 left it out there. The same host can still begin again.
- Changed: while the equity is above the range of a double or not a number, limits in cash on the drawdown and the daily loss, the limit on losing days and the margin call do not act. In a script, an equity that is not a number reaches a limit in percent, and one above that range reaches a drawdown limit in percent. While the equity is below that range, a margin call closes the whole position at market and a daily loss limit acts at once, one in cash only on a day that began above zero. 1.16.0 stopped such runs with an error.
- Fixed: a percent fee on a fill at a price below zero is a credit: 1% on 2 units at -100 is -2, which adds 2 to the profit. 1.16.0 charged 2.
- Added: each trade in the report sink has a new last field, `entry_commission`, which the header names too.
- Changed: `best_trade` and `worst_trade` in the report's summary are `null` when no trade has closed, in `pineforge-run` and in `run_json.py`; 1.16.0 printed 0. A closed trade that earned exactly 0 still gives 0. A complete `pf_report_sink_summary_v1` gives NaN for both when no trade has closed (#1722).
- Added: `scripts/run_strategy.py` also writes `engine_trades_tv_digits.csv`: the trade list with 32-bit digits, as a chart platform exports it. Prices, profits, percentages, run-up and drawdown are the nearest 32-bit float in its shortest form; the quantity has all its digits. The cumulative profit is added in full and rounded once (#1677, #1681).
- Added: beside that list, `scripts/run_strategy.py` writes `engine_trades_tv_percent.csv` with run-up, drawdown and cumulative profit of each trade in percent, and `engine_trades_tv_figures.json` with `largest_win_pct` and `largest_loss_pct`, rounded to 12 decimals (#1681).
- Changed: when `docker/run_json.py` refuses a `--trade-start-ms` value, its message names the range that is taken, -9223372036854775808 to 9223372036854775807 milliseconds.
- Fixed: `docker/run_json.py --so strategy.so` finds the library in the current folder, and so does `--so ./strategy.so`. 1.16.0 looked for it in the system's folders only and said that it can't be loaded.

### Requests, charts and time

- Added: historical runs can use `calc_on_order_fills` together with a supplied exchange rate series; 1.16.0 could refuse this.
- Changed: inside a request of another symbol, the flags for the first and last bar of a session come from that symbol's own bars; 1.16.0 used the chart's. Requests are set up before the first calculation, so early values are no longer lost.
- Fixed: with several trading windows, an empty window could mark the wrong bar as the first or last of a session. The first bar that traded opens the session. A comma starts a new session, which only a bar that reaches its end closes, and `U` joins windows.
- Fixed: a bar at 1970-01-01 00:00 counts as a real time; 1.16.0 read it as no time and could miss a change of day.
- Changed: the bar magnifier keeps a bar's high or low even when it comes very close in time to the open or close; 1.16.0 dropped it there.
- Fixed: when a run had only a chart symbol, `scripts/run_strategy.py` could use another instrument's session calendar. It now checks a single calendar file against the full instrument name or, if absent, the chart symbol, and stops when they don't match. A bare symbol such as `ABC` matches `X:ABC`.
- Fixed: a `request.security()` timeframe longer than the chart's and no multiple of it, such as `"90"` on a 60-minute chart, now returns true periods where the run has bars that are finer than the chart and divide the request (its input or an auxiliary feed), whether the timeframe is fixed or known only during the run. With lookahead off it is the last period that has ended by the chart bar's end, with lookahead on the period that holds the chart bar's start. A live run reads the same periods, with `lookahead` on as far as the bars go by the chart bar's end; 1.16.0 showed the period that begins inside the chart bar with `lookahead` on, and with gaps on, `lookahead` off and a fixed timeframe it gave `na` where a period ends inside one. Without such bars the periods are put together from whole chart bars: a chart bar belongs to the period in which it opens, and the chart bar that reaches the period's end completes it. 1.16.0 gave each chart bar as it is when a fixed request was shorter than two of them. Fixed or chosen, the request adds the run warning `request_timeframe_not_multiple` (#1700).
- Fixed: the `time` of a `request.security()` in minutes with `lookahead = barmerge.lookahead_on` is the requested bar's own opening. Where the first chart bar in it came later, at the chart's start or after a daily break, it was that chart bar's time (#1768).
- Fixed: a day asked for as 1440 minutes is a timeframe in minutes: `timeframe.isdaily` is false, and `time("1440")`, `time_close("1440")` and the `time_close` of a requested or a charted bar of 1440 minutes give the opening and the close of the day, also on a day of another length and when the clocks change. Where a comma parts the hours, or a day off trades for the next trading day, each part of the day is a bar of its own: with `1500-0500,0845-1345` the night closes at 05:00, `timeframe.change("1440")` is true on the first bar of the night and of the day part, and `timeframe_bars_back = 1` leads from the day part to the night. With `0845-1345E0845-1346` the day part closes at 13:46, as the last bar of a shorter chart does. 1.16.0 gave the chart bar's own opening for `time("1440")`, `time_close("1440")` and the `time_close` of a chart of 1440 minutes (#1763).
- Fixed: where `U` joins a night and a day, a trading date can last longer than 24 hours, such as a Monday's that opens on Friday's evening, or the date for which a day off trades. On a shorter chart `time_close("1440")` now counts on from that opening over the weekend and the day off, 24 hours each time and up to the date's own close, and so does `time_close()` for minutes that don't divide a day, such as `"420"`, with and without `bars_back`. 1.16.0, where a comma joined such hours, gave the bar's own opening for `"1440"` and began the count of the others again each day.
- Fixed: on an intraday chart, a request of `"1440"` with lookahead off is calculated like one of `"1D"` and shows the day's close on the day's last bar. 1.16.0 had a separate calculation for it and sent the script's other requests through that one, too (#1581).
- Fixed: on a date that trades behind its hours alone, such as the evening of a holiday, a request of `"1440"` with `lookahead` off holds all bars of that evening and comes with the last of them, as one of `"1D"` does. 1.16.0 ended it with the first bar of the evening and showed that bar's prices until the next day was over.
- Fixed: in a run that is given all of its trading days, `time("D")` is the listed opening of the day, as `time_close("D")` is its listed close. On a day that opens at another time than the hours do, `time`, `time_close` and `timeframe.change` in minutes count from it, too: with the hours `0930-1600` and a day from 11:00 on, `time("240")` is 11:00 and then 15:00. 1.16.0 gave the usual opening and counted from it.
- Fixed: in a run that is given all of its trading days (`symbol_calendar_days`), a chart of weeks or months that the run puts together from shorter bars holds every listed day whole and shows the opening of its first one, as a requested week or month does. A listed day can begin with trading on the Friday before, which the list counts for Monday. 1.16.0 left that trading in the chart's bar before, and a week requested with a fixed timeframe didn't hold it at all. It gave the chart's bar the time of Monday's opening or of the first of the month, also where that one is no trading day. Put together from daily bars, such a chart keeps the Monday with which a week or a month begins, in its own bars and in requests, also on hours such as corn's, `1900-0745,0830-1320:23456`. 1.16.0 could take that Monday for a week or a month of its own; a requested month without `lookahead` then showed Monday's close in place of the finished month's. The `time` of such a bar is Monday's opening on Sunday's evening and `time_close("D")` is Monday's close, as on a chart made of shorter bars; 1.16.0 gave Friday's evening and, on a chart of weeks, a close on Saturday.
- Fixed: a daily chart that a run puts together from smaller bars has one bar for a holiday whose trading counts for the next day, where the run is told so: by its list of holidays (`session_holidays`) or of all trading days (`symbol_calendar_days`) or, beside an auxiliary feed, by the chart's own bars (`strategy_set_chart_bars`). Both lists count in a live run, too, and the list of holidays also in a native C++ program. A live chart of days that single trades make goes by both lists as well, on hours within one date. With `calc_on_every_history_tick` only the list of holidays counts. Of these three 1.16.0 had only the list of all trading days, and it made two bars of such a holiday.
- Added: with the run's list of holidays (`session_holidays`) a chart of several days, weeks or months follows the same rule, for a script and for a native C++ program, in a backtest and in a live run. Trading on a Friday off opens the next week's bar, and trading on a month's last day, if it is off, opens the next month's. Where a script's bars show that the Saturday behind such a Friday trades, too, both dates count in the Saturday's week and month, and a daily chart has one bar for them. The bar before it is over with its last day that trades. A trade that a native program makes at the close of such a bar has the opening of the first day off behind it as its time; in an ordinary week it has the next Monday's. A script's trades keep the opening of their bar. 1.16.0 had no such list.
- Fixed: `request.security` for `"1D"` on a chart of 1440 minutes reads the whole trading day, also where the day holds two bars: with a holiday whose trading counts for the day after it, or with hours in two parts. With lookahead on, both bars show that day; without it, the second one does. The same holds on charts of 721 to 1439 minutes. 1.16.0 took each bar for a day of its own (#1763).
- Fixed: `weekofyear` is the ISO week: weeks begin on Monday, and the one that holds the year's first Thursday is week 1. 1.16.0 counted from the year's first Monday, so the weeks of 2019, 2020, 2025 and 2026 were one too low, and 1 January 2021 was in week 0 instead of 53 (#1781).
- Fixed: a requested week, month, quarter or year whose first days were off is whole when the data begin no later than its first trading time. A session counts as off when the list of holidays names it, or when an intraday chart begins on the evening of its date and has no bar of it. On the intraday chart of a stock such a week or month read `na` until the next whole one had closed (#1740).
- Fixed: with a supplied account-currency rate series, `strategy.convert_to_account` and `strategy.convert_to_symbol` now return `na` on bars before its first point, and the run still warns. They returned the amount unchanged there, and still do when no rate is supplied at all (#1707).
- Changed for C++ programs: `strategy_convert_identity_or_warn` converts the amount where a rate is known for it, the account's or that of a pair which was handed in; 1.16.0 gave the amount back unchanged on every path. On a bar before the pair's first rate it gives `na`. Without any rate the amount still comes back as it is. Both record the warning `currency_conversion_rate_unavailable`.
- Fixed: with an account in another currency, a Pine run has no rate until the currency pair's first whole day is over and its next one has opened. Until then the rate counts as 1 and `strategy.convert_to_account()` gives `na`, so sizes in percent of the equity, money tests and results of the first days can change. `scripts/run_strategy.py` reads a file of the pair's daily closes this way, and the file can name the hours of the pair's day. A curve of ready points is used as it is (#1728).
- Fixed: with an account in another currency, a script's order is paid for in the account's own currency: what the money has for one unit is worked out there and cut to ten digits. 1.16.0 worked it out in the chart's currency, where the tenth digit can come out otherwise, so it could take an order for the whole equity that the account couldn't pay.
- Added: `strategy_set_currency_rate_series` takes the rates of any two currencies, each from its time on, so `request.currency_rate("EUR", "JPY")`, a request with `currency =` and `strategy.convert_to_account()` on a symbol in a third currency work when you hand in the pair. A request with `currency =` takes the rate at the opening of the requested bar, and for the close of a week or a month on a shorter chart the one at the opening of its last day. 1.16.0 knew one rate only, from the chart's currency to the account's, and stopped for every other pair. The engine reads the pair under the name the script uses, divides by the other direction when only that one was handed in, and never works a rate out over a third currency. When a pair is missing, the message names it and says how to hand it in.
- Changed: inside `request.security()`, `request.currency_rate()` is `na`, with a warning, on a requested bar that opens before the pair's first rate; 1.16.0 stopped the run there. Everywhere else it is the rate at the requested bar's opening, as in 1.16.0, and `strategy.convert_to_account()` and `strategy.convert_to_symbol()` take the same one.
- Added: the batch runner, the Docker image and `pineforge-live` take conversion rates as one list, `currency_rates`, with an entry for each pair: `{"from": "EUR", "to": "JPY", "times": [...], "rates": [...]}`. It stands in the `--syminfo` file; the live runner takes it as `--syminfo currency_rates='[...]'`. In 1.16.0 the Docker image knew one rate only. `run_json.py --metrics-only` also stops now when the engine refuses one of the symbol's facts; 1.16.0 dropped the fact and ran on. Correct the fact, or leave it out.
- Changed: `pineforge-live` takes a script that names an account currency: the symbol's own, written as `currency.USD` or as `"USD"`, or, on closed bars, another one when `currency_rates` holds the pair. 1.16.0 refused every script that names one. The symbol's currency is that of `--syminfo currency=CODE`, else USD. Without a rate, an account in another currency is refused with both names.
- Fixed: a script with `currency = "USD"` as a text on a symbol that the run names as USD no longer converts its money by an account rate that the program hands in. 1.16.0 did so, and knew only `currency.USD` as the same currency.
- Fixed: with `currency = currency.USD` in the script, a rate that the run hands in (`account_currency_fx` or a series of rates) counts as long as nobody names the symbol's currency. 1.16.0 took such a symbol to be in USD and left the rate out without a word, so sizes and amounts were off. If you name the symbol's currency as USD, the rate isn't used.
- Fixed: `scripts/run_strategy.py` lets a daily conversion rate count from the opening of the pair's next day in the file. Friday's close comes in when the pair opens again after the weekend, no longer from Saturday 00:00 UTC on as in 1.16.0. Sizes, margin and results can change on a chart that is open at the weekend. The file has to hold every day of the pair.
- Fixed: `time` and `time_close` with several weeks, such as `"2W"`, now read the same periods as `timeframe.change`: weeks counted from each year's first Monday. `time` could give the opening of a single week, and in some years the periods began on the wrong Monday; `time_close` could give the end of a single week. A period opens with its first trading day. It closes where the next one opens on an intraday chart, and with its last session on a daily or higher one (#1726).
- Fixed: `time` and `time_close` with several days, such as `"2D"` or `"3D"`, read the same periods as `timeframe.change`, counted from the year's first trading date, instead of the single day. `time` is the opening of the period's first trading date; `time_close` is the next period's opening on a chart shorter than a day, and the end of the last date's session on a daily or longer one. A list of all trading days (`symbol_calendar_days`) can end before the data. If it knows the year from its first day on, the count goes on from the list's last day with the usual hours, as `timeframe.change` and requests already counted in 1.16.0.
- Fixed: a live run that goes on past the second new year after its loaded bars counted periods of several days, such as `"2D"` or `"3D"`, wrongly from there on. Requests and `timeframe.change()` now count every year. On daily bars, a year's last period of a single day now has its value on that day, not on the next bar.
- Changed: on a chart of several days or weeks, such as `2D` or `2W`, the last chart bar now takes all of its finer bars from a second feed (`strategy_set_aux_security_feed`). 1.16.0 took only those of its first day or week. A longer request that ends with a chart bar is complete on that bar, also where the last finer bars are missing; on a chart of weeks on a market that never closes 1.16.0 gave it one chart bar later.
- Changed: a chart of months takes a feed of finer bars for its requests (`strategy_set_aux_security_feed`), as a chart of days or weeks does, if the feed's timeframe divides a day. 1.16.0 refused every such feed as not finer than the chart.
- Fixed: from the feed of `strategy_set_aux_security_finer_feed`, too, the last bar of a chart of days or weeks now takes the bars of all its own days and no others. 1.16.0 counted the plain length from its opening: on `2D` over a weekend the Monday was missing, a week that opened on a Tuesday took in the next Monday, and a day of 25 hours lacked its last hour.
- Fixed: on `forex`, `cfd` and `crypto`, a request for several days and `timeframe.change()` with them count a Saturday or Sunday that has bars inside the session hours, also where the hours name other days, such as `0930-1600:23456` or `1700-1600:23456`. Only a list of all trading days (`symbol_calendar_days`) without that date leaves it out then. 1.16.0 added it to the days before, so a `"2D"` of Thursday and Friday held the Saturday as well (#1683).
- Fixed: on the last bar of the data `request.security()` without `lookahead` no longer gives a bar of several days, such as `"2D"`, that still has a day to come. 1.16.0 gave it there if the timeframe is fixed.
- Fixed: the last row of a file with bars of two or three days ends with its last trading day, by the hours and the days off that the run knows. On the last chart bar 1.16.0 could lack a week or a month that ends there, or, on hours with a night apart from the day, show one that goes on.
- Added: `bars_on_unnamed_day` warns once, with the date and what to do, when a script requests a day or several days and the chart has bars inside the session hours on a date that these don't name, such as a Saturday beside `0930-1600:23456`. It says what became of the date: a trading day like the others, a part of the next one behind a night of its own, or no day at all where the list of all trading days leaves it out, too. Behind such a night it also comes if the data end on that date and a request with `lookahead` for a week or a month can show their last prices too early: let the data go on up to the next trading day.
- Added: `chart_bars_from_usual_opening` warns once, with the date and what to do, when the list of all trading days (`symbol_calendar_days`) opens a day at another time than the session hours and the run joins the chart's bars from shorter ones. These bars count from the usual opening on that day, as in 1.16.0. Give the day its hours as well (`strategy_add_syminfo_session_correction`, `session_corrections`), and they count from its own.
- Fixed: on a day that this list or the exchange's own daily bar opens inside a chart bar, requests and arrays of a timeframe shorter than the chart's keep all of their rows. There a requested bar can go on behind the end of a chart bar that the run joins from shorter ones. It was given out at that end, and its later rows were in no bar. It comes whole, with the chart bar that reaches its end.
- Added: `days_stamped_at_a_close` warns once when the run's daily bars are stamped at the session's close, such as a share's at 16:00, and so with weekly and monthly ones. Each counts as the one that ends there. If your file stamps each at the close before it instead, stamp them at their openings; else a week or a month begins a bar late and ends with the first bar of the next one. It also comes for an auxiliary feed of such days beside a chart of weeks or months, if no chart bar opens at the price of its first day: then nothing tells whether a day ends at its stamp or opens behind it. A few daily bars with neither a Friday's stamp nor a Sunday's raise it as well, such as three at 17:00 beside `1800-1700`. The run reads each as the day that opens next, but the values of another symbol go by the close, so they can be a day old.
- Fixed: the exchange's own weeks or months beside a chart of days (`strategy_set_native_security_feed`) tell by their prices where that file stamps its days. Round the clock a file that stamps each day at its end, at the next midnight, is read right; 1.16.0 showed the exchange's week or month there one bar before it was over. On other hours a file that stamps each day at the close before it, Monday's at Friday's, is read right, too, and without the warning `days_stamped_at_a_close`; in 1.16.0 a month beside the exchange's weeks held the first day of the next one there.
- Fixed: a request for several days, a week or a month whose timeframe the script works out while it runs takes in a Saturday or Sunday with trading, as every other request does. 1.16.0 ended such a week on Friday, and gave `"2D"` day by day.
- Fixed: a weekly or monthly `request.security()` without lookahead no longer shows a day from behind the end of the data: a Saturday that only the exchange's daily bars have, behind a last Friday.
- Fixed: on a chart of weeks or months, an array of days from `request.security_lower_tf()` has a Saturday or Sunday with trading in the chart bar that holds its bars. 1.16.0 lost it on a chart of weeks.
- Fixed: `request.security()` with several weeks, such as `"2W"` or `"3W"`, reads the same periods as `time` and `timeframe.change()`: each year counts its weeks from its first Monday, and the days before that Monday belong to the last period of the year before, which can be shorter. 1.16.0 counted all weeks on from 29 December 1969, so in many years the periods began on another Monday. A native host's periods of several weeks keep the count of 1.16.0 (#1726).
- Fixed: `time`, `time_close` and `timeframe.change()` with several months, such as `"3M"` or `"5M"`, went by the single month. They now read the same periods as `request.security()`, and these open and close as periods of several weeks do. Each year counts its months from January, so its last period can be shorter: with `"5M"` the periods begin in January, June and November. 1.16.0 counted the months of such a request on over the new year; a native host's periods still do.
- Changed: `time` and `time_close` now treat a session text without any hours as no session: `time("60", "no hours here")` equals `time("60")`. Such a call used to give `na` on every bar, so a script that never traded because of it can now trade at every hour (#1691).
- Fixed: the timeframe text `"S"` now means one second, as `"1S"` does and as `"D"`, `"W"` and `"M"` mean one of theirs. In 1.16.0 `timeframe.in_seconds("S")` gave 0, `timeframe.change("S")` was always false, `time_close("S")` gave the bar's opening, a request of `"S"` stopped the run, and a run or a feed with bars of `"S"` was refused.
- Fixed: a run that is started without a timeframe (an empty `input_tf`) now takes the distance between its bars as the timeframe, for example 30 seconds, 10 or 45 minutes, 12 hours, two weeks or a month. 1.16.0 took the nearest of ten (1, 3, 5, 15, 30, 60, 120, 240, D and W): bars of 45 minutes ran as "30" and monthly bars as "W", and `timeframe.period`, `time_close` and every request read that wrong name. Where the distance is no timeframe, or could be one of several, the run now stops before the first bar and asks for `input_tf`. A run that states its timeframe is as before. The C++ function `detect_timeframe()` gives the same answer, and an empty text where there is none. For fewer than two bars 1.16.0 gave `"1"`.
- Fixed: a run that gives `script_tf` and leaves `input_tf` empty takes its rows for the chart's own bars when more of the distances between them are as long as those bars than shorter: `"3D"` on a market with weekends, `"1M"`, or `"240"` with two bars a day. 1.16.0 took the rows for shorter or longer ones: on a market with weekends it refused a chart of `"3D"`, and on one of `"1M"` it put two months into one bar.
- Fixed: two texts for one timeframe, such as `1D` and `D`, `1W` and `W` or `1M` and `M`, are now the same timeframe for the bars and for the chart. 1.16.0 took daily bars handed in as `1D` on a chart of `D` for finer bars: `request.security` with lookahead on read the longer period's value so far instead of its final one, a weekly or monthly bar was dated to the first day of the calendar instead of the first day that trades, and a native run set up with `D` and started with `1D` was refused. Runs with equal texts keep their values.
- Changed: a text that is no timeframe, such as `"4H"`, stops the run: `time()`, `time_close()` and `timeframe.change()` with `Cannot parse resolution '4H'. - Invalid format`, `timeframe.in_seconds()` with `Invalid value of the 'period' argument ('4H') in the 'timeframe.in_seconds()' function.`, `request.security()` with `Invalid value of the 'timeframe' argument ('4H') in the 'security' function.`. 1.16.0 took the number at its beginning, so `"4H"` counted as 4 minutes. Write minutes: `"240"`.
- Fixed: `time` and `time_close` with several days and hours in the call, such as `time("2D", "0930-1600")`, gave the single day. They now join the days that the text names, holidays too, counted from 1 January of each year. With such hours, a call for several days, a week or a month skips a period in which no bar opens before the hours of its last day end: it is `na` until the next period opens, and shows that one on every bar.
- Fixed: inside a request of the chart's own symbol the time and session words speak of the requested bar, as they do for another symbol: `time_close`, `timeframe.change()`, `timeframe.period`, `timeframe.in_seconds()` and the `session` flags. 1.16.0 could answer for the chart's bar. This holds with `lookahead` on and on a chart with extended hours too: with lookahead, `session.isfirstbar` in a `"240"` request is true on every chart bar of the day's first four hours. In a request of the chart's own timeframe the flags are those of its bar and no longer those of the bar before (#1678).
- Fixed: `run_backtest` answers a script's `request.security()` and `request.security_lower_tf()` as `run_backtest_full` does with empty timeframes. 1.16.0 left them empty and said nothing. A request of a symbol without data now stops such a run, too: hand in its bars with `strategy_set_symbol_feed` first.
- Fixed: a script that chose its timeframe on each bar could get `na` from `request.security()` even though a second, finer feed had the data.
- Fixed: `request.security()` gives a requested bar its value on the chart bar that ends it, also when a single bar of the run makes it: a day of one 390-minute bar, a month with a single trading date, or, where the script works the timeframe out while it runs, the chart's own timeframe and that of the run's input. 1.16.0 gave each of them with the first bar of the next one, so `"60"` on a 60-minute chart came one bar late. A C++ `TimeframeAggregator` completes such a period on its only bar, too.
- Fixed: in a live run, a request with `lookahead` on whose period opens inside a chart bar, such as `"1M"` on a chart of weeks or `"1W"` on one of five days, gives on that chart bar the period that holds the bar's first day, as over history. The period that has just opened comes with the next chart bar. 1.16.0 showed the new period so far there, and with gaps on it gave a value on every chart bar.
- Fixed: on a chart of several days that a run puts together from shorter bars, such as `3D`, a request with gaps keeps the value of a week or month that ended on an earlier day of the chart bar. 1.16.0 took it away with the next day where the script chooses the timeframe while it runs, and gave no value at all with a fixed one.
- Fixed: a request that the script chooses while it runs no longer stops the run (`runtime context accepted frontier`) on a chart bar outside the hours of the chart's symbol: a bar after the close, or on a day that neither the hours nor the list of trading days name. Bars before the open are read, too. Such a chart bar lasts as long as its timeframe says, but not beyond the next opening of the hours. 1.16.0 read nothing on the early bars of the first day and stopped on the first bar outside the hours behind it: a late one, or an early one of the next day. On hours with a night and a day, such as `1700-0100,0900-1500`, it stopped on the first Friday evening with trading, too.
- Changed: with `lookahead` on, a `request.security()` for a timeframe finer than the chart's that the script works out while it runs shows the requested bar at the chart bar's opening, as one with a fixed timeframe does. 1.16.0 gave the last requested bar that had come by then, with `lookahead` on or off.
- Fixed: with `lookahead` on, a `request.security()` that the script works out while it runs shows a new requested bar from its first input on, also where the last inputs of the bar before are missing. 1.16.0 kept showing the bar before until a second input came.
- Fixed: on a market with closing hours, `request.security()` with a fixed timeframe gives a finished day, week, month or run of several days on its last chart bar also where the second feed (`strategy_set_aux_security_feed`) has no bars: before it begins and in a hole. In 1.16.0 a day came one chart bar late before that feed began, longer periods were `na` there, and in a hole a week or a month came early (#1764).
- Fixed: `request.security()` without lookahead gives a period its value on the chart bar that ends it, also where the last of the finer bars is missing there. 1.16.0 gave it one chart bar later: with a fixed timeframe in a live run from trades, and over history with one that the script chose while it ran.
- Fixed: the last bar of a supplied daily file ends with its own day, also where the chart's bars or finer ones go on after it. 1.16.0 counted every later bar into it, so a requested week or month could end one bar early there (#1771).
- Fixed: on hours that begin with a night part, such as `1500-0500,0845-1346`, a requested day with daily data supplied ends on the next day's first chart bar where its own last chart bar is missing, also with finer bars supplied beside the chart. There 1.16.0 gave it one chart bar early (#1421).
- Fixed: weekly and monthly requests could return `na` before finer data began, and higher timeframes could miss candles in later gaps, with and without lookahead. They now use the chart candle whenever the finer feed has no bars for that time. This holds for requests on Heikin-Ashi bars too.
- Fixed: with gaps on, a request kept the value of the bar before when its second, finer feed had no bars. It now returns `na`.
- Fixed: with gaps and lookahead on, a `request.security()` of a shorter timeframe shows each requested bar on one chart bar alone. Where no requested bar opens with a chart bar and the chart bar before has shown the last one already, it reads `na`; 1.16.0 showed that one again.
- Fixed: inside a request of another symbol, `timeframe.change()` and changes of a 2D or 3D period follow that symbol's own bars and trading days; 1.16.0 compared with the chart's previous bar. For `time()` and `time_close()` with a bar offset this fix concerns C++ hosts only: the 1.16.0 converter refused them inside `request.security`.
- Fixed: on a 45-minute chart, an hourly request inside a condition or loop could lock in the first 45 minutes. It now waits for the bar that reaches the hour or ends the session.
- Fixed: on split or shortened trading days, requests could miss an earlier opening, stop at the usual close, or show an early close a day late. They now follow the day's listed hours.
- Fixed: a 1,440-minute chart merged separate trading windows. It now shows a bar for each window and marks only the final one as last. With gaps on, a 1,440-minute request shows that window's own close.
- Fixed: when clocks went back, a daily request could finish during the first pass of the repeated hour. It now waits for the actual closing time.
- Fixed: without a calendar, C++ `ta::VWAP` calls that pass no timezone or session start again at each UTC midnight before 1970 as well; a Pine script's `ta.vwap` already did in 1.16.0.
- Changed: where a day has several trading windows, `session.isfirstbar`, `session.islastbar` and their `_regular` forms follow the session text. After a comma a new session starts, with its own first and last bar; windows joined by `U` share one first and one last bar. 1.16.0 marked one pair for the whole day. After a comma, a window without trades, or data that stops early, no longer makes an earlier bar the last one.
- Changed: `session.islastbar` goes by the timetable, in historical and live runs alike. It is the bar that reaches the end of the day, on a chart with pre-market and post-market bars the end of the post-market. A day that brings no bar there has none, and the final bar of the data is no longer the last one only because the data stop. A list of trading days or hours gives the end of the days it names. Without a list, on a chart of the usual hours of a market that closes, it is still the last bar before the next day. On a market that never closes the hours alone tell it: a date that falls silent before its end has no last bar; 1.16.0 gave the flag to the last bar before the gap. Inside a request it isn't: a requested day that stops trading ahead of the end of its hours has no last bar, unless a list gives that end. `session.islastbar_regular` follows the same rule for the regular hours (#1684).
- Fixed: without a list of trading dates, `request.security_lower_tf()` inside a condition or loop could lose the last element of its array when only that element's last input bar traded. The element is now finished at its own end.
- Changed: `request.security_lower_tf()` accepts a timeframe that does not divide the chart's, for example `"2D"` on a weekly chart. Each element belongs to the chart bar in which it ends. A chart of months takes finer timeframes too. 1.16.0 stopped the run.
- Changed: `request.security_lower_tf()` accepts the chart's own timeframe, also as an empty text, for another symbol and in whatever way the run gets its bars. The array then has one element, the chart bar itself. 1.16.0 stopped the run. A longer timeframe still stops it.
- Fixed: on a chart of monthly bars, `request.security()` for `"M"` gives the chart bar's own month when the script chooses the timeframe while it runs. 1.16.0 gave the month before.
- Fixed: on a chart of several months, such as `"3M"` or `"12M"`, months are requested like other shorter timeframes. `request.security_lower_tf()` takes `"M"` there, `request.security()` reads monthly data supplied for it, and an `"M"` that the script chooses while it runs reads that data or the finer bars supplied beside the chart. 1.16.0 stopped the run for the array, and for the values it took the chart's own bars for months.
- Fixed: inside a requested bar, `request.security_lower_tf()` compares timeframes by their unit first and by their number second. `"14D"` asked for in a weekly request and `"6W"` or `"40D"` in a monthly one give an array of the bars that end there; 1.16.0 stopped the run (#1770).
- Changed: inside a request, `request.security_lower_tf()` stops the run when its timeframe is larger than that request's. The unit decides before the number here, too, so `"D"` is larger than `"1440"`; write `"1D"` or `"1440"` for both. The message now names the two timeframes. 1.16.0 could go by the chart's timeframe instead: on a weekly chart, `"D"` inside `"1440"` gave the days of the chart's bar.
- Fixed: A request inside the expression of another one runs on the bars of the outer one. It read the chart's bars, up to the chart bar at which the outer request was calculated.
- Fixed: A request inside the expression of another one runs on the bars of the outer one also when one of the two, or both, are of another symbol. 1.16.0 stopped the run there.
- Fixed: a request inside one whose timeframe the script chooses while it runs reads that one's bars, too. It gets every row of the outer bar, also of one with several weeks or months, and none behind it; with `lookahead` on the outer request it reads the bar to its end. 1.16.0 could leave out the outer bar's last row, gave an array inside `"2W"` its second week alone and stopped the run for one inside `"3M"`.
- Fixed: when a live host announces more bars than it has supplied, `last_bar_time` follows the chart's own openings over nights, weekends and month ends.
- Fixed: on a chart built from finer bars `last_bar_time` is the opening of the chart's last bar, the value that `time` has there. 1.16.0 gave the time of the last finer bar.
- Changed: a request of several months, such as `"2M"`, with `lookahead` on groups those months into one period and gives its final close from the first chart bar of the period; with gaps on it comes on that bar only. 1.16.0 handled each month on its own.
- Changed: a request of several months, such as `"2M"`, ends with the last of them on file where the exchange's own bars are cut inside the trading hours. Beside months that are cut at 22:00 UTC, `"2M"` ends April an hour behind New York's hours `1700-1700`, as `"M"` does. 1.16.0 ended it with the hours.
- Fixed: a request of several months, such as `"2M"`, whose timeframe the script picks while it runs takes those months together with `gaps` on, with Heikin-Ashi prices, in a live run and in an array too; 1.16.0 handled each month on its own.
- Fixed: a request of several months, such as `"3M"`, holds all of its months in a run that also has the symbol's own daily bars, or finer bars beside a daily chart. 1.16.0 gave each month there as a bar of its own.
- Changed: on historical bars a request of a longer timeframe with `lookahead` on gives a period's final values from the first chart bar that opens in the period, in every form: with gaps on (then on that bar only, and `na` on the others), on Heikin-Ashi bars, on a chart that is built from finer bars, on a chart of months, for a timeframe that is no multiple of the chart's, when the run supplies data for the timeframe and when the script chooses the timeframe on each bar. 1.16.0 gave unfinished values in all of these. The bars that a live run is given at its start read the same. The last, unfinished period still follows the price.
- Fixed: with `lookahead` on and a fixed timeframe, the week or the month in which the chart ends also has the days that the exchange's own bars (`strategy_set_native_security_feed`) know behind the chart's last bar, on charts of minutes and of days. 1.16.0 ended it with the chart, except a week on a chart of days.
- Changed: inside a request, `ta.ema`, `ta.macd` and `ta.tsi` stay `na` until they have a full length of values and then start from the average. 1.16.0 started from the first price when the script chose the timeframe on each bar, and on a daily or longer chart whose finer data begins with the chart.
- Changed: `request.security_lower_tf()` has one element for each requested bar that ends in the chart bar, however many input bars it has, dated by its own opening. A stock's day from 9:30 to 16:00 gives seven bars of an hour, the last one from 15:30 on. 1.16.0 counted input bars: it left out a short last bar, and behind a missing input bar it filled elements from the next period. With hourly bars and the hours `0900-1200`, an array of days that is written in the script was empty there on a chart of weeks. A closing print belongs to the last bar before the close or to none; 1.16.0 made one more element of it where the finer bars beside the chart were as long as the elements. On a day that the run lists with an early close, a chart bar that opens before the close has no element that opens behind it. A chart bar without finer bars gives an empty array; 1.16.0 kept the array of the bar before. Where a run joins the chart from shorter rows, 1.16.0 could also give elements to the wrong chart bar if the timeframe is written in the script: with the hours `0930-1600` the 60-minute bar of 14:30 had the quarter hours from 14:00 to 14:45, and on a chart of days each day's hours came with the next day's bar. If the script works the timeframe out while it runs, the last element came one chart bar late where the elements are as long as the rows. Only a bar whose time is not over yet is left out, where the data end or in a live run. An array now reads the second finer feed as well (`strategy_set_aux_security_finer_feed`).
- 2.0.0, breaking: the engine no longer makes bars up for a request. Where nobody handed in bars of the requested timeframe or finer, `request.security` reads `na` and `request.security_lower_tf` gives an empty array; the run goes on and names the request in the new warning `request_bars_not_loaded`. 1.16.0 stopped the run, or filled the array with bars made from the chart bar's open, high, low and close. To get values, hand in finer bars: as the run's input, or beside the chart's bars with `strategy_set_aux_security_feed` (in the container `--aux-security-feed` with `--aux-security-input-tf`). A timeframe chosen during the run now reads such a feed too; in 1.16.0 it stopped the run or got made-up bars.
- Changed: `request.security` on a timeframe finer than the chart's reads the same bar whichever way the bars come in: with lookahead on the one at the chart bar's opening, with lookahead off the last one that is over by the chart bar's end. So `"45"` on a 60-minute chart reads the bar from 0:00 to 0:45 on the day's first chart bar and the one from 0:45 to 1:30 on the second. In 1.16.0 a feed beside the chart's bars gave the rows up to the chart bar's end there. On a chart cut out of finer bars a script's request with lookahead on read the last finer bar, over history as in a live run, and a past inside it, such as `close[1]`, moved once a chart bar only. Where the last finer bar of a chart bar was missing, a fixed request without lookahead could already read the first one of the next chart bar, and one whose timeframe the script chose while it ran read the requested bar before the last. The second, finer feed (`strategy_set_aux_security_finer_feed`) now serves requests with lookahead and on Heikin-Ashi too.
- Added: `request.security_lower_tf()` can request another symbol.
- Changed: `request.security` of another symbol now runs on a chart that the engine cuts from finer input (in the container `PINEFORGE_SCRIPT_TF` above the input timeframe). Its bars are merged by the chart bar's own times, as on a chart whose bars are handed in. 1.16.0 stopped such a run with `symbol_feeds_refused`, reason `chart_input_aggregated`; no run gives that reason any more.
- Added: `request.security` and `request.security_lower_tf` read another symbol also where the script works its name out on each bar: generated code asks `make_runtime_security_cursor(symbol, timeframe, lookahead, gaps, lower_array, heikinashi, ignore_invalid_symbol, count)`. Each symbol needs its own feed (`strategy_set_symbol_feed`), keeps a history of its own and is read by the rules of a request with a fixed symbol. A symbol without a feed stops the run on the first bar that reads it (`other_symbol_feed_missing`). The call of 1.16.0 took no symbol and read the chart's own bars.
- Added: a request can read only the last bars of its series, as many as its `calc_bars_count` asks for. Before them a value is `na` and an array is empty. Requests of one symbol and timeframe read the same bars, as many as the largest count asks for (pineforge-4pass/pineforge-codegen-oss#806).
- Added: a compiled script can run on the chart's last bars alone: its class says how many in `last_chart_bars()`, and `chart_bars_asked_for()` works the number out from what its requests say. `bar_index`, `last_bar_index`, the indicators and the requests of the chart's own bars start with the first of those bars; every other request still reads the bars before it. A script that says nothing runs on the whole chart as before.
- Changed: a Heikin-Ashi request with `lookahead` on, for a timeframe finer than the chart's and read from supplied finer data, gives the previous requested bar when none has started yet at the chart bar's time; 1.16.0 gave the bar that starts after that time.
- Fixed: with the bar magnifier, a request with `lookahead` on no longer makes another request of the script get its price one step late.
- Fixed: in a run from trades (`strategy_stream_push_tick`) `request.security()` and `request.security_lower_tf()` read every trade of an input bar. 1.16.0 gave a request with a fixed timeframe the first trade of each input bar only, so that a requested day closed at the first trade of its last bar and missed later highs, lows and volume. Without lookahead a request now takes an input bar when it is over; with lookahead its bar follows each trade and completes when its last input bar is over.
- Changed: the bar magnifier picks its finer timeframe from a finer table on more charts: 2 seconds on a 15-second chart (1.16.0: 1 second), 30 minutes on a 1,440-minute chart (60 minutes) and 4 hours on a 7-day chart (1 day).
- Changed: when finer data doesn't divide the magnifier's step, such as 3-minute data for 10-minute steps, its bars are grouped by the time of their last trade; 1.16.0 went through every one of them.
- Changed: when a run supplies all five columns (open, high, low, close and volume) for the chart's own bars, every chart bar with a supplied row uses it; 1.16.0 used the input data.
- Added: `strategy_set_chart_bars` gives a run over history the chart's own bars when its input is finer than the chart. A chart bar that opens at the time of one of them has its open, high, low, close and volume, and orders still fill along the finer input. A chart bar without one is built from the input. With the bar magnifier on, every bar handed in is a chart bar, also one without finer bars: it walks its own open, high, low and close. A `request.security` that whole chart bars fill, such as four hours on a chart of one hour, is put together from these bars and not from the input.
- Fixed: over history `request.security` of the chart's own symbol and timeframe, also with an empty text for the timeframe, reads the chart's own bars, one on each chart bar, whichever way the bars came in. Bars that `strategy_set_chart_bars` hands in for the chart are the request's bars too. On a chart that the run cuts from finer input, 1.16.0 put the request together from that input. Where a chart bar's last finer bar was missing, a fixed request with `lookahead` on read the first finer bar of the next chart bar there, and without `lookahead` one whose timeframe the script chose while it ran read the chart bar before it. At a weekend that trades it showed another close than the chart's bar, without `lookahead`: with the hours `1700-1600:23456` and a list of all trading days (`symbol_calendar_days`), `"W"` left out the bars of a Sunday afternoon with which the chart's week ended; with `1500-0500,0845-1345:23456`, beside the exchange's own daily bars (`strategy_set_native_security_feed`), `"D"` showed the Saturday's close on a chart bar that holds the Saturday and Monday.
- Fixed: on a chart of months beside the exchange's own daily bars (`strategy_set_native_security_feed`), a `request.security` of the chart's own symbol and timeframe, such as `"M"`, gives each chart bar itself, also the last one, where 1.16.0 gave the month before.
- Fixed: on a chart of weeks or months, a request for the chart's own timeframe shows the exchange's bar of that very week or month also where the file (`strategy_set_native_security_feed`) stamps each bar at its own end, such as 16:00 on the month's last day. Without `lookahead` 1.16.0 showed an earlier month there, such as March's close on April's bar.
- Fixed: a run whose input is finer than the chart can have a feed of its own for its `request.security` calls, such as minutes beside a daily file on a chart of weeks. The chart's bars cut that feed: those that the run joins from its input, or the chart's own ones that `strategy_set_chart_bars` hands in. The orders fill along the input. In 1.16.0 the input's bars cut the feed, so without lookahead each request ended with the first day of the chart bar: on weeks joined from days `"60"` showed Monday's last hour. Still refused, with a sentence: a daily file that stamps the first day of a chart bar inside the hours of the day before.
- Changed: with `calc_on_every_history_tick`, finer data may miss bars or hold flat ones; 1.16.0 refused it. A requested value can be read at every calculation, where 1.16.0 could give 0.
- Changed: with `calc_on_every_history_tick`, `barstate.isnew` and `barstate.isconfirmed` are true at every calculation on a historical bar; 1.16.0 set them only at the first and the last one.
- Fixed: `calc_on_every_history_tick` on a chart of several days that the run joins from shorter bars by the dates that trade, such as `3D` from 30-minute bars of a stock, is refused with a sentence that names the way out, in a backtest and at the start of a live run; 1.16.0 stopped such a backtest with an internal error.
- Fixed: with `calc_on_every_history_tick`, a market that trades round the clock on days that its hours name, such as `24x7:23456`, runs over a weekend; 1.16.0 refused the run there with `missing chart interval in history tick input`. Any market round the clock also runs over a day off and behind an early end that the run lists.
- Changed: with `calc_on_every_history_tick`, the data may have a closing print, one more bar stamped at the close itself, such as 16:00 for `0930-1600`. The chart's bar that holds this time gets it, as in a run that calculates once a bar; on a chart whose bars end at the close it is a bar of its own. 1.16.0 refused the run.
- Changed: `timeframe.change()` with several days, such as `"2D"`, counts the days of the trading calendar, also those without a bar; 1.16.0 counted days with bars. With `"2W"` it groups two weeks, counted from the year's first Monday; 1.16.0 reported a change every week.
- Fixed: a request of two or more days, such as `"2D"`, counts a trading day without a bar when the run lists the symbol's holidays (`session_holidays`) or, in a C++ program, all of its trading days (`set_symbol_calendar`). 1.16.0 had no list of holidays. Such a day was skipped on stocks, indexes and futures, and later periods of that year opened a day off. Once one holiday is given, list all of the run's: requests of two or more days then count every other scheduled day, with or without a bar.
- Fixed: on hours with a night before the day, such as `1500-0500,0845-1345`, `"2D"` and longer leave out a day off that the run isn't told of. Only the evening in front of such a day trades, and it belongs to the next trading day, as it does for `"D"`, in `time()`, `time_close()`, `timeframe.change()`, requests and a chart of several days that the run joins from shorter bars. In 1.16.0 `timeframe.change("2D")` and requests counted the day off as a trading day, and behind it their pairs began on the wrong day; `time("2D")` and `time_close("2D")` gave the single day everywhere.
- Fixed: on such hours, beside a chart of weeks or months from a file, shorter bars (`strategy_set_aux_security_feed`) show the run which days traded. The night ahead of a day off belongs to the next day with trading, so ahead of a Friday off it belongs to the next week, also if nobody told the run of that day. With weeks stamped at Monday's midnight, 1.16.0 gave that night's last price as the day's close in the week before.
- Changed: with a trading calendar or a list of days off, `time("W")` and `time("M")` give the opening of the first day that trades, also when the list gives that day other hours. On an intraday chart `time_close` of a week or a month is the opening of the next one, on its first day that trades, also after a short last day. 1.16.0 did not look at holidays and could give a wrong day.
- Fixed: on hours without Mondays, such as `0930-1600:3456`, `time("W")` gives the opening of the week's first day that trades, and on an intraday chart `time_close("W")` gives that of the next week. 1.16.0 gave Monday's for both.
- Changed: on a chart of days a Saturday that trades beside hours such as `0930-1600` ends its week, also where the run isn't told of it: over history `time_close("W")` is its close on every bar of that week, and so is `time_close("M")` on every bar of a month whose last trading day it is. `time_close` in a request of that week or month says the same. A live run that isn't told names it from the Saturday's own bar on. 1.16.0 named Friday's close on the bars before, and on the Saturday's bar the end of the next week or month.
- Fixed: on a chart whose daily, weekly or monthly bars are stamped at midnight, before their hours, `time("W")`, `time("M")` and `timeframe.change` count the first bar of a week or a month with that week or month. On daily bars 1.16.0 counted it with the one before.
- Fixed: on such a chart `time()` and `time_close()` of a longer week or month with `bars_back` or `timeframe_bars_back` name the same times as on bars stamped at the opening. In 1.16.0 the week after Monday, 5 January, opened on that Monday again, and the month before began a day too early.
- Fixed: on a chart of daily bars stamped at midnight, `time("D")` and `time_tradingday` show the bar's own day. 1.16.0 showed the opening of the day before on bars stamped at midnight of the exchange, and the date before on bars stamped at 00:00 UTC.
- Fixed: on a chart of days that are stamped at their close, a requested week, month or longer that the last bar of the data doesn't end is no longer shown there without lookahead; 1.16.0 showed the exchange's whole week, with prices from later days.
- Fixed: on a chart of days that are each stamped at the close of the day before, `request.security()` for a week or a month beside the exchange's daily bars (`strategy_set_native_security_feed`) holds its own days alone. In 1.16.0 the first day of the next one was in it, too, with `lookahead` on and off: beside hours with a night apart from the day a week closed at the price of the Saturday behind it.
- Fixed: on a chart of days that are stamped at their close, a requested month whose only bar is that of its last day, as behind a rest of the share, shows on that day; 1.16.0 showed it a bar late. With lookahead a month beside the exchange's own ones shows the exchange's bar from its first day on; 1.16.0 showed that first day alone there.
- Fixed: on a chart of the exchange's own daily bars, a request of a shorter timeframe that the script names, such as `"60"`, and `request.security_lower_tf` end with the day's own last trade, however the file stamps the days. In 1.16.0 a day stamped at its own close, such as a share's at 16:00, had the hours of the next one: with `lookahead` off Monday's bar showed Tuesday's prices. A day stamped at midnight on a market that opens on the evening before showed the evening behind it, which belongs to the next day, also in front of a day off.
- Fixed: on a chart of single days stamped at their own close, on hours in one stretch, a request of several days, such as `"2D"`, and `timeframe.change("2D")` count each day for its own date and have the same days as with a file stamped at the opening. 1.16.0 counted it for the date behind it, so every pair of days was one day off.
- Fixed: beside the exchange's own daily bars (`strategy_set_native_security_feed`), `time("D")` and `time("W")` on a chart within the day give the opening of the session with which the day or the week begins, however those bars are stamped, also with `bars_back` and `timeframe_bars_back`. 1.16.0 gave the stamp of the supplied bar: 00:00 UTC for a New York day that opens at 09:30. With bars stamped at 09:00 beside hours from 06:00 on, it named Monday on Tuesday's early bars, and from Friday 09:00 on it named Friday as the week's opening.
- Changed: in a request of several days, of weeks or of months, such as `"2D"`, `"W"` or `"M"`, `time_tradingday` is the last trading day of the requested bar: in a `"W"` request a Friday in most weeks, and the day before it where that Friday is off. 1.16.0 gave the first one.
- Fixed: on a chart of several days, of weeks or of months `time_tradingday` is the date of the bar's last trading day, as in a request; 1.16.0 gave the first one's.
- Fixed: on hours that begin a day at night, such as `1500-0500,0845-1345`, `time("W")` and `time("M")` tell a week or a month that began before the first bar with the opening that the later ones have, for example Friday's evening; 1.16.0 gave Sunday's.
- Fixed: with a night apart from the day, as in `1700-0100,0900-1500`, `time_close("D", bars_back = -1)` on the last bar of the data is Monday's close when that bar is a Friday's, also beside the exchange's own daily bars. 1.16.0 named a Saturday.
- Fixed: on hours such as `1900-0745,0830-1320` with named days, a time several bars ahead of the last bar of a week counts on from Sunday's evening: 19:00, 19:30, 20:00 on a chart of half an hour. 1.16.0 gave 19:00 for each of them, and from a last bar inside that evening the bar's own time.
- Fixed: on such hours a chart whose first bar is a Monday's by day gives Friday's evening as the opening of that day and of its week, as on every later Monday, also inside a chart where Friday's evening has no bar; 1.16.0 gave Sunday's evening there in `time("D")` and `time("W")`.
- Fixed: a session with other hours on some weekdays, such as `0900-1000:2|1100-1200:3`, uses the hours of the bar's weekday; 1.16.0 used the first hours, and only on the weekdays named last. A space at the end no longer switches the weekday limit off.
- Known difference: on a market whose session text lists its hours by weekday, a day can have no daily period of its own. Periods around a weekend can begin or end on another day than expected.
- Changed: hours that name no days mean Monday to Friday; 1.16.0 read them as every day. A market that trades at the weekend names its days, for example `1700-1600:1234567`, or uses `24x7`. Without them a run can't tell a lost weekend from a rest. Where such hours begin with a night part, the night before a weekend belongs to Monday's day and to Monday's week.
- Fixed: a live run of a weekday market given without days no longer stops at Monday's first bar; 1.16.0 stopped there.
- Fixed: a live run on a weekly chart goes on over a week that begins with a day off, when its bar carries the date of the first trading day, at midnight or with that day's opening. 1.16.0 refused that bar and the next one as "off the input grid", because it took such bars only in steps of seven days.
- Fixed: a live chart of weeks whose session hours name no days takes finer weekend bars where there are some, and no longer requires them; 1.16.0 required them. A missing weekday bar still stops the run (#1683).
- Added: a live run goes on after a day off or a short day that the run lists (`session_holidays`, `session_corrections`), in the engine and in `pineforge-live`; 1.16.0 had no such lists and stopped there for missing bars. An evening beside a day off has all of its bars or none (#1757). What still comes behind the close of a short day ends no run: a bar or a trade for a chart bar that has been calculated there is in no bar of the chart, and no order trades in it. The run names the first one in the warning `bars_in_no_chart_bar`; `pineforge-live` names it on standard error where it joins the chart's bars itself.
- Changed: a live run that stops for a missing bar says when the first missing one opens, by the clock of the exchange, and names the two lists that take a day off or a short day (#1757).
- Fixed: in a live run of hours with an evening and a day, such as `1500-0500,0845-1345`, an evening counts from its first bar on for the next day that trades, also before a weekend or a listed day off. A day, a week and a month begin and end on the same bars as in a run over all bars (#1757).
- Fixed: on hours that begin a day in the evening and end with a slot shorter than a chart bar, such as `1500-0500,0845-1346` on 15 minutes, a requested day, week or month comes on the chart bar that ends it. Where that slot has no bar, the last day of the data stays open. With a bar in that slot 1.16.0 gave a day, a week or a month one chart bar early, already with that bar's price in it if the timeframe is fixed. Without one it gave a week or a month on `forex`, `cfd` and `crypto` with the first chart bar of the next session.
- Fixed: on such hours the day's last bar of a requested timeframe that is no multiple of the chart's, such as `"40"` on a 15-minute chart, comes on the chart bar that ends the day, too. With a bar in that slot 1.16.0 gave it one chart bar early if the timeframe is fixed. Without one it gave it with the first chart bar of the next session on `forex`, `cfd` and `crypto`, but not where the timeframe has bars of its own (`strategy_set_native_security_feed`). A timeframe that the script works out while it runs came that late on every market.
- Fixed: where the run's bars don't divide such a timeframe, the request has its own bars in the night before a weekend, too. 1.16.0 showed only the first one of that night, up to the next trading day.
- Fixed for native hosts: on hours that begin a day at night and leave less than a whole bar before the close, such as `1500-0500,0845-1346` in bars of 15 minutes, a week of a declared series, and a bar that is put together within the day and ends with it, comes with the day's last whole bar in a run over all bars, also for the types `forex`, `cfd` and `crypto`; 1.16.0 gave both with the first bar of the next session there.
- Fixed: `time_close` is no longer `na` on a chart bar that opens in a midday break and trades only behind it. On a market that trades from 09:00 to 11:30 and from 12:30 to 15:30, the hourly bar of 12:00 ends at 13:00, so a rule such as `hour(time_close) == 13` holds there (#1789).
- Fixed: on a chart with early and late hours `time_close` is the bar's end also before the open and behind the close, in a run that was given the regular hours alone; in 1.16.0 it was `na` there. With `0930-1600` an hourly bar of 09:00 ends at 09:30, where the hours open, and one of 16:00 at 17:00. A bar that opens in a break has its end, too. `time_close(timeframe.period)` says the same. On an early or a late bar 1.16.0 gave the bar's opening or a time before it.
- Fixed: on a chart of several days, weeks or months, such as `"2D"` or `"3M"`, `time_close` is the end of the last session that takes place in the bar, as `time_close(timeframe.period)` gives it. It went by calendar days and didn't look at listed days off, so a two-day bar of a Friday and a Monday closed on the Friday. Requests that go by the end of the chart bar follow it.
- Fixed: a chart of several weeks or months that the run joins from shorter bars, such as `"2W"` or `"5M"` from daily ones, begins its count anew in each year, as requests and `time` do. 1.16.0 counted on over the new year, so in many years the bars began on other days: the two-week bar of 30 December 2024 went on to 12 January. On charts of several months, requests also took the end of each month for the end of the chart bar. Signals and orders of such charts move with their bars. A native host's bars keep the count of 1.16.0, unless its spec sets `NativeRunSpec::restart_periods_each_year`.
- Fixed: a chart of several days that a run puts together from shorter bars, such as `"3D"` from hours, opens its bars with the hours of their first day also where the file has bars before the hours. In 1.16.0 a bar of `"2D"` that begins on a Monday opened on the Sunday before, and the first bar of a `"3D"` chart was left out.
- Fixed: a chart of several days, of weeks or of months that a run puts together from daily bars stamped at midnight, at the exchange or in UTC, holds the bars of its own dates, over history, live and over a range. Each bar counted for the day before, in 1.16.0 too: a week from Monday to Friday held Tuesday to Monday, a month held the first day of the next one, and their orders filled at another day's prices. A file could also begin with one bar too many, which held its first day alone. A live run now takes such bars also on a market that opens on the evening before.
- Fixed: a week or a month requested on a daily chart whose bars are stamped at midnight, at the exchange or in UTC, holds the bars of its own dates and is over with its last one. So it is with the midnight of a place further east where that lies on the date before and ahead of the market's close, such as London's at 19:00 in New York beside `0400-2000`, in a live run, too: such a file has its Mondays on Sundays, and by that the run knows it. 1.16.0 counted each bar for the day before, so a week from Monday to Friday held Tuesday to Monday and showed on that Monday. With the hours told, a week that the script requested during the run held Tuesday to Friday there and left its Monday out. Without hours `time("W")`, `time("M")` and `timeframe.change` read bars stamped at midnight UTC by their dates now, too.
- Fixed: a daily file can stamp each day later than the close of its own date, as at 23:59, or at the midnight of a place further west, such as 17:00 beside `0900-1500`. Each day counts for that date now, on the chart, in every request and in a live run. The run knows such a file by its bars on Fridays and none on Sundays. On such a chart 1.16.0 showed another symbol's prices a whole day early and put the days of `"2D"` together one day off, and with the midnight of such a place a live run stopped at its first new bar.
- Fixed: daily bars handed in with `strategy_set_native_security_feed` and stamped at midnight, by the exchange's clock or by UTC, no longer move the count of the bars within a day on hours that run over midnight, such as `1700-1600`. On a day whose first hours have no bar 1.16.0 took the stamp for a late opening, so bars of 90 minutes requested with a fixed timeframe, `time("90")` and `timeframe.change("90")` counted from midnight on that day.
- Fixed: where the exchange's own daily bars (`strategy_set_native_security_feed`) end before the chart, 1.16.0 gave the week and the month with a fixed timeframe in which they end in pieces: up to the last but one of these days, the last one alone, and the rest from the chart's bars. Now each is whole, and if these bars end inside it, the chart's bars make it.
- Fixed: a week or a month without bars of its own is made of the exchange's daily bars (`strategy_set_native_security_feed`, in a native program `authoritative_bars` of a declared `"D"`), also where the run has no bar on the first of these days: it has their prices and the time of the first. 1.16.0 gave such a week the prices of the run's own bars, with the time of a later day: in a script where the run's bars have a hole there, in a native program also where the run begins inside the week or the month. Where the exchange's days ended before the run, a program got the last of them as a week or a month of its own.
- Fixed for native hosts: a bar of a declared series that has the exchange's bars (`authoritative_bars`) has the opening of its session as its time and comes with the last input of that session, however the file stamps its days or weeks. In 1.16.0 its time was the file's stamp, such as 00:00 beside the hours `0930-1600`. Days stamped at their close came a day late, days stamped an hour behind the opening with the first input of the next day, and weeks stamped so a week late.
- Fixed: a live run takes daily bars that are stamped at midnight UTC also where this midnight lies in the trading of the day before, as beside `0400-2000` in New York in winter. 1.16.0 refused Monday's bar there as a gap.
- Fixed: a chart of weeks or months that the run joins from daily bars stamped at the close of hours that open again on the same date, such as 17:00 beside `1800-1700`, has each of them in its own week or month. 1.16.0 put a Monday's bar into the week before.
- Fixed: beside the exchange's own days (`strategy_set_native_security_feed`) or a second feed, a chart of weeks or months can be run from a file that stamps each bar at the last close before it, such as a week at the Friday's close in front of it. The prices show it, also where each day closes at a price of its own, and each bar counts for its own week or month. 1.16.0 counted it for the one before, so the bars of a `2W` chart began a week off.
- Fixed: `time` of a bar of several days that the run joins from days stamped at their close is the opening of its first day, in a script and in the trade list. 1.16.0 gave the close of the day before, and left the first bar of a `3D` chart out.
- Fixed: a chart of several days, such as `2D` or `3D`, that the run joins from daily bars stamped at their own close, such as a share's at 16:00 or those of `1800-1700` at 17:00, has the same dates in each bar as one joined from bars stamped at the opening. In 1.16.0 that hung on the date with which the data began: some of these runs stopped with `native script interval lookup failed`, in others each bar behind a new year began a day late. A day that closed early, which nobody had told the run, put three days into a `2D` bar there, and each bar behind it began a day late as well.
- Fixed: a chart of several days, such as `2D` or `3D`, that the run joins from daily bars which a file cuts inside the trading hours, such as at 21:00 UTC beside `1800-1700`, runs to its end, and each of its bars holds the days of its own dates, also the short day of a Sunday's evening. In 1.16.0 such a chart stopped with `native script interval lookup failed`, or left out the first days of the data.
- Fixed: a chart of days, weeks or months whose bars are stamped at their own close gives its requests the prices of the same bars, where an auxiliary feed stands beside it. The prices of that feed show how the file is stamped, also round the clock, where one day's end is the next one's opening. For a chart of weeks or months the exchange's own daily bars (`strategy_set_native_security_feed`) show it, too. On a chart of days 1.16.0 took each stamp for the opening: a request for minutes showed the next day's prices, and a requested week held the wrong days.
- Fixed: `time_close` of a daily bar that ends at 17:00 beside `1700-1700` or `1800-1700`, and is stamped there, is that time, if the file has a bar at Friday's close. 1.16.0 gave a later time.
- Fixed: where the hours leave no close between two days, as `1700-1700` does, and the exchange's daily bars are stamped behind the opening, as at 18:00, a Friday counted for the next week and the last day of a month for the next month as soon as the run had bars from 17:00 on. Each of these bars keeps its date now and lasts one day at most, so the trading of a Sunday from 17:00 on belongs to Monday's day, week and month. On a chart within the day a requested day comes with the chart bar that holds its last price; 1.16.0 showed it one chart bar later.
- Fixed: the exchange's own days, weeks and months (`strategy_set_native_security_feed`) and a chart's daily bars can come from a file that the midnight of another place cuts, such as 16:00 UTC for Taiwan and Hong Kong. Where the prices of the run's bars or the weekdays of the stamps show the cut, each bar lasts from its stamp to the next one, and weeks and months are made of such days. 1.16.0 ended them with the market's hours: on a chart of such days `"W"` and `"M"` could show a price from behind the chart bar. Where the data begin with a Monday's opening, the day that holds it can have its stamp on the Sunday. Its week, and a month that begins with it, are shown now, too; 1.16.0 left them out.
- Fixed: on hours without a close between two days, such as `1700-1700`, several days (`"2D"`) count a weekday without a bar for every type of symbol, unless the run is told that it was off. So a pair of days that begins with such a weekday opens with it. 1.16.0 counted it for `forex`, `cfd` and `crypto` alone: for any other type the pair opened with the first day that had a bar, and the pairs behind it began a day later.
- Changed: on hours without a close between two days, such as `1700-1700`, a weekday off that nobody named belongs to its week and its month all the same: without `lookahead` `"W"` and `"M"` end with the first bar behind that day. Name the day in `session_holidays`, and they end with the day before. On a chart of weekly bars that are stamped at their close 1.16.0 showed such a month as finished with its last trading day.
- Fixed: a holiday can share the exchange's daily bar with the next trading date, also where nobody has told the run. On a chart of weeks or months that the run joins from shorter bars, on hours such as `0900-1600`, the week in front of it now ends with its Friday. 1.16.0's `time_close` gave Thursday's close there, and requests without `lookahead` lacked that Friday's day and a month that ends with it.
- Fixed: requested bars in minutes, `time("480")`, `time_close("480")` and `timeframe.change("480")` keep one count beside daily bars of the exchange that are all stamped behind the opening, as at 18:00 beside `1700-1700`. On a day without a chart bar between 17:00 and 18:00 1.16.0 took the stamp for a late opening and counted from 18:00, on every other day from 17:00. With `lookahead` on, a requested bar of such a day showed prices from behind its end.
- Fixed: the exchange's own daily, weekly or monthly bars (`strategy_set_native_security_feed`) can be stamped between two sessions, as on the evening before. The first of them on a chart of shorter bars is shown as well now; 1.16.0 made that day, week or month from the chart's bars.
- Fixed: the exchange's own days, weeks and months beside a chart of weeks or months (`strategy_set_native_security_feed`) can be stamped at midnight of a place east of Greenwich, such as Tokyo or Berlin. A request now has the first of them, too. On the first bar of a chart of months 1.16.0 showed nothing for `"M"`, and with `lookahead` on the whole month's prices for `"D"` and `"W"`.
- Fixed: weeks or months on file (`strategy_set_native_security_feed`) that another place's midnight cuts, as at 16:00 UTC, can be stamped on the last date of the one before. Each now counts for the week or the month that begins there and is over with it, also in a file of only two of them. 1.16.0 counted the last one for the week or the month before and showed it up to almost its whole length ahead of its last price. The cut can lie in the last hour of a trading day, too, as at 13:00 beside `1500-0500,0845-1345`; on a chart of hours 1.16.0 showed nothing there when the first of them was over. Beside days that are cut at the same midnight it is so, too, on a chart of these days and on one of weeks or months made of them. There 1.16.0 showed the week or the month in progress to a request that the script makes while it runs, also without `lookahead`, and on a chart of weeks a request in the script's text came a bar late.
- Fixed: the exchange's own months can be dated by the midnight of another place, such as London's. If a month begins in the middle of a week, that stamp can lie inside the last session of the month before. Without a list of all trading days, `"M"` on a chart of days then showed the old month's close a day too early. 1.16.0 did so where a midnight dates the daily bars as well.
- Fixed: a file of days, weeks or months (`strategy_set_native_security_feed`) can come from another source than the run's bars, with prices some ticks beside theirs, or all of them higher or lower by about the same, as where dividends are taken out. Where another place's midnight cuts such a file, or only dates its days, the shape of its bars now tells the run which day each of them holds. A request shows it with that day, and with the file's own prices. 1.16.0 could show a day's last price some hours before that day was over. Where the shapes tell nothing, as on a market that hardly moves, `days_cut_elsewhere` says so, but not always for a file with fewer than ten days, seven weeks or four months.
- Fixed: the exchange's own weeks and months (`strategy_set_native_security_feed`) can be cut a few hours behind the opening of a session, as at 00:00 UTC beside `1700-1700`. Beside a chart of days each shows with the day that holds its last price. 1.16.0 showed such a week a day late where the chart's days are stamped at their openings, and with Friday's bar already, two days before that price, where they are stamped at their closes. A chart of weeks or months that the run joins from days leaves such a file of its own timeframe out, so a request for it shows the chart bar itself. 1.16.0 showed the file's bar of the week before there.
- Fixed: a file can cut its days an hour behind the market's opening in summer, as at 22:00 UTC beside `1700-1700` in New York, and have weeks of whole sessions beside them. Such a week now opens with the short day of the Sunday's evening. In 1.16.0 that day counted for the week before: on a chart of days `"W"` showed a finished week one bar late, and with `lookahead` the new one from Monday on. A requested week or month begins with the short day of a Sunday whichever midnight cuts the file, such as midnight UTC, also on a chart of weeks or of two days that the run joins from such days. Such a chart's own week still ends with it, as in 1.16.0.
- Fixed: a `request.security()` whose timeframe the script works out while it runs takes its prices from the exchange's own bars of that timeframe (`strategy_set_native_security_feed`), as every other request does, or for a week or a month without any from the daily ones. So a requested day closes at the exchange's close. 1.16.0 gave the close of the run's last bar in it. The exchange's bars from before the run's first one come first, from `security_range_start_ms` on. With `lookahead` on, the week and the month in which the chart ends also hold the exchange's daily bars from behind that end, where these go on.
- Fixed: the exchange's own daily, weekly or monthly bars (`strategy_set_native_security_feed`) can have other stamps than the daily bars that the chart is run from, such as midnight where these have the opening of the session. Each counts for its own date there, too. With the hours `1800-1700` and official days stamped at midnight UTC a requested week ended a day early in 1.16.0, and so did two weeks on a chart of weeks.
- Fixed: the exchange's own daily, weekly and monthly bars (`strategy_set_native_security_feed`) can be stamped at their own close. The prices of the chart's bars show it, for weeks and months also on a chart of days, weeks or months. 1.16.0 took each for the session that opens next, so a requested day came a day late and a week a week late.
- Added: `exchange_bars_stamped_at_a_close` warns once where neither the stamps nor the prices of the exchange's own bars tell whether they end there.
- Fixed: a requested day goes through every day that the exchange's own daily bars have (`strategy_set_native_security_feed`), also one on which the chart has no bar, as while trading is halted. Without lookahead the first chart bar behind the halt then shows the last of these days, `close[1]` is the day before it, and `bar_index` has counted each. 1.16.0 left such days out.
- Changed: beside the exchange's own daily bars stamped on the evening before, a requested day with `lookahead` on shows from its stamp on, also where its first rows come earlier. With the hours `1700-0100,0900-1500` Monday's night trades on Friday, and Friday's bar stays through that night with the exchange's prices. 1.16.0 added the rows of the night to Friday's bar.
- Fixed: the exchange's own daily bars (`strategy_set_native_security_feed`) can be whole trading days that are stamped at another place's midnight, such as 23:00 beside `1700-1600`. The run tells such a file by its opening prices: most of its bars open at the price of the first row of their session. A requested `"D"`, `"W"` or `"M"` then begins and ends with the session, and its opening is its `time`. 1.16.0 had each bar begin at its stamp: on a chart of an hour such a day was over with the bar of 22:00 and not with the session's last one, that of 15:00. Whole weeks and months that are stamped so begin and end with their days, too, also where the file has only one or two of them. 1.16.0 gave the hours in front of the first stamp as a finished week of their own.
- Changed: a daily bar that is stamped at the session's close, such as 16:00 beside `0930-1600` or 13:45 beside `1500-0500,0845-1345`, counts for the day that ends there, in every request. 1.16.0 counted it so in a requested week or month, but for the next day in several days, such as `"2D"` or `"3D"`. If your file stamps each day at the close before it, Monday's at Friday's, stamp each at its opening instead, or hand in shorter bars, too (`strategy_set_aux_security_feed`). The run warns of such stamps (`days_stamped_at_a_close`). Where a night comes ahead of the day, as with those last hours, another place's midnight can lie between the close and that evening, at 14:00, and stamp each day an hour ahead of its night. The list of all trading days, shorter bars or the exchange's weeks and months tell the run now, and each bar counts for the day that opens next. 1.16.0 counted it for the date of its stamp, so a week ended with the first day of the next one. Where nothing tells it, the run still does so, and warns of it, too.
- Fixed: a chart bar of weeks, months or several days that is joined from shorter bars opens with its first day that trades, by the hours, the days off and the hours of single dates. In 1.16.0 a week whose Monday is a holiday opened on that Monday, and a month that begins on a weekend opened on the weekend. The bar's `time` and the times of its trades move with it.
- Fixed: on hours that put a night of its own before the day, such as `1500-0500,0845-1345`, a request without `lookahead` for several days or months, such as `"2D"` or `"M"`, that ends with a Monday comes with Monday's bar on a chart of days, also in a live run and on the last bar of the data. 1.16.0 left out a month that ends with the last bar of the data. Where the script works the timeframe out while it runs, it gave the request one bar late on every such Monday. A live run on such a chart stopped with the bar behind the first Monday.
- Fixed: on hours with a night before the day that name their days, such as `1900-0745,0830-1320:23456`, a chart of days or weeks that the run joins from shorter bars opens Monday on the evening on which its bars begin, also where that is Sunday's, and closes it on Monday. `time("D")`, `time_close("D")` and the week say the same, `time("D")` on a chart within the day, too, and so do all of them inside a request of another symbol. 1.16.0 opened such a Monday on Friday evening and closed it on Saturday. A chart of weeks or months that the run joins from daily bars stamped at their openings opens on that evening, too.
- Fixed: on hours with a night before the day, such as `1500-0500,0845-1345`, a Saturday that trades is one day with Monday where nothing else is said of it, whether or not the hours name their days. One daily bar runs from Friday's evening to Monday's close with Monday's date, and the new week and the new month open with it, in `time()`, `time_close()`, `timeframe.change()`, `time_tradingday` and every request, also on a chart within the day and on one of weeks or months joined from daily bars. 1.16.0 closed that bar on the Saturday, in the old week and month, and within the day it began the week on the Saturday's evening. The list of all trading days or hours of its own for the date (`session_corrections`) give the Saturday a day of its own, and so does a Monday off.
- Fixed: on such hours a Saturday that trades in front of a Monday off counts as a day of its own in `"2D"` and longer, too, where the run is told of the Monday alone (`session_holidays`). The evening behind the Saturday belongs to the next trading day. 1.16.0 had no such list. It put that evening into the Saturday's bar on hours that name their days. On hours that name none it counted the evening as one more day, so the pairs behind it held other days.
- Fixed: on a chart of weeks a requested month, or several of them, opens with its first session, also where that lies inside a week. `time` in a `"M"` request for October 2024 is the opening of Tuesday, the 1st, as `time("M")` gives it; 1.16.0 gave that of the first weekly bar, Monday the 7th. Weekly bars don't show a day off inside a week, so list it (`session_holidays`).
- Fixed: on a chart of weeks with daily bars beside it (`strategy_set_aux_security_feed`), last month's close is that of the month's last trading day. In 1.16.0 `request.security(syminfo.tickerid, "1M", close[1], lookahead = barmerge.lookahead_on)` gave the close of the week that holds this day, mostly one from the month after. The same holds for every longer request whose period can end inside a chart bar of several days, weeks or months, such as `"3M"` or `"14D"`, with lookahead on or off, whether its timeframe is fixed or chosen during the run.
- Fixed: on a chart of weeks with daily bars beside it (`strategy_set_aux_security_feed`), a request for several days, such as `"2D"`, counts the days of that file alone. 1.16.0 counted the date of each chart bar as well. Where the weeks are stamped on their Monday and one of these was off, `"2D"` and `"3D"` showed the price of another day from there on.
- Fixed: on a chart of weeks or months with daily bars beside it (`strategy_set_aux_security_feed`), a request without `lookahead` no longer shows a day of the next chart bar. 1.16.0 showed the first one of it where each daily bar is stamped at the last close before it, Monday's at Friday's. It did so, too, on a chart whose bars are stamped at midnight, where a Monday's night opens on Friday's evening, as with `1500-0500,0845-1345`. And on a chart of `2W` from bars that are stamped at their closes it showed the last one of it. The exchange's own daily bars (`strategy_set_native_security_feed`) can have such stamps beside a chart of weeks, too: in 1.16.0 `"M"` held the first day of the next month there, with `lookahead` on and off.
- Changed: on a chart of weeks or months whose daily bars beside it (`strategy_set_aux_security_feed`) are stamped where each day ends, `time` of a requested day is the opening of that day, as with bars stamped at their openings. 1.16.0 gave the stamp of the file.
- Fixed: on a chart of weeks, a request of `"7D"` with `lookahead` on gives the seven trading days that hold the week's opening, with their final values, where the run has the days: as its input or as a second feed. `"5D"` has its final values as well in a week with a day off, where its days go on behind the week. 1.16.0 gave the price so far.
- Fixed: on a chart of weeks or months with a file of days beside it (`strategy_set_aux_security_feed`), each bar has the days with its own dates, also where the two files stamp their bars at different times of the day. In 1.16.0 a week stamped at its opening, beside days stamped at midnight, had Tuesday to the next Monday, so requests showed a price from behind the week's end, also without lookahead. With both files stamped at midnight the first week lacked its Monday, and the last one had the Monday behind it where the file of days went on.
- Changed: a request whose periods can end inside the run's own bars of several days, weeks or months adds the warning `request_timeframe_not_multiple`, such as `"1M"`, `"14D"` or `"7D"` on weekly bars alone. It is put together from whole bars there: a month takes each week that opens in it. On bars of weeks or months, hand in daily bars as a second feed. On bars of several days, hand in the daily bars, too, as a second feed or as the input, and list every day off of that year in `session_holidays`, New Year's Day among them.
- Fixed: on hours with a night before the day, such as `1500-0500,0845-1345`, a chart of months that the run joins from daily bars shows each month once, also where a Saturday trades and the Monday behind it is the last date of the month. A `request.security` of the same months, and the plan of a chosen range, have the same bars.
- Fixed: on a chart of the exchange's own daily bars, on hours with a night before the day, the bar of a Saturday that trades shows another symbol's prices up to the Saturday's close, also where the run isn't told of the date. On hours that name their days, as `1500-0500,0845-1345:23456`, 1.16.0 showed them up to Monday's close.
- Fixed: on a chart of the exchange's own daily bars, on hours with a night before the day, such as `1500-0500,0845-1345`, a Saturday that trades and has a bar of its own closes on its own date, and Monday opens with the evening behind it, in `time("D")`, `time_close("D")` and `timeframe.change("D")`. The Saturday's `time_tradingday`, its `"2D"`, its week and its month are Monday's. If Monday is off and the bars are stamped at midnight or at their own closes, the Saturday counts for itself, as if the run had listed it. 1.16.0 took the two bars for one day.
- Fixed: the exchange's own daily bars (`strategy_set_native_security_feed`) can leave out a holiday with a short session. On a chart of days that the run joins from shorter bars, `"D"` without `lookahead` shows the day in front of it on that day's own chart bar. 1.16.0 showed the one before it there.
- Changed for live runs: with the confirmed-bar receipt, `pineforge-live` takes every `request.security` of the chart's own symbol whose period isn't below the chart's, with any expression, any `gaps` and any number of them, on closed bars. 1.16.0 took six written forms of a single request, each on named chart periods only. A `varip` value is taken on every chart period, 1.16.0 took it on one minute only. A library with the original receipt alone stays refused. Each refusal now says why in plain words: another symbol, a period below the chart's or known only while the script runs, lookahead, ticks.
- Breaking: a live chart of one minute follows the rule of every other chart timeframe. On a calendar with trading hours, minutes of the closed market are refused in the warmup file, in the feed and in a ledger that holds them, and the refusal names the first one. 1.16.0 took them in the feed and asked for them in a warmup file that goes past a session's close. Take these minutes out of the warmup file and the feed and begin a new ledger; let 1.16.0 deliver first what the old ledger has not sent. Charts round the clock have no such minutes.
- 2.0.0, breaking for live runs: no ledger of 1.16.0 or an earlier version goes on with `pineforge-live` 2.0.0. Every strategy library has to be built again, and a ledger belongs to one build of its library. Let the previous runner deliver what the old ledger has not sent, compare the strategy's open position with your broker's, and begin a new ledger.
- Changed: a ledger of one-minute input under a coarser chart is refused as the ledger of another deployment, and that message now names this case among its examples. 1.16.0 had a message of its own for it.
- Changed for live runs: with the confirmed-bar receipt, `pineforge-live` takes `process_orders_on_close=true` on closed bars, declared or set with `--override`, with every kind of order, alone or beside requests and `varip`. 1.16.0 refused it for every strategy, and refused every other override beside the declaration. An order fills at the close of the bar it was given on and is reported after that close, so a broker can no longer trade at that price. On ticks, and for a library with the original receipt alone, it stays refused.
- Added for live runs: before its first new input, `pineforge-live` says once on stderr which lots the strategy holds after the warmup and the recorded inputs: side, units, entry price and entry ID of each, the oldest first, or `nothing`. No action tells of an entry made in the warmup, but one will tell of its exit. stdout, the ledger and the deployment's identity stay as they are.
- Added for live runs: a live run by whole bars can say that nothing traded for a while. `stream_advance_time(ms)`, in C `strategy_stream_advance_time`, and `{"type":"time","ts":…}` for `pineforge-live` with `--mode bars` name the time, and the next bar may open behind a pause that the hours don't name. The call makes no bar. A bar that opens before that time is refused. In 1.16.0 a run by bars refused the call, and so did a program with declared series or a rate curve; the bar behind the pause was taken for a gap.
- Added for live runs: a feed can say that it sends closing prints, one more bar, or trades, stamped at the close itself. The chart's last bar of the day then waits for the print and holds it, as in a run over all bars at once. So does a requested bar that ends with it. The setting is `NativeRunSpec::closing_prints`, in C the bit `PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS`, for a script `strategy_set_syminfo_metadata(s, "closing_prints", 1)`, and for `pineforge-live` `--syminfo closing_prints=1`, or `"closing_prints": true` in the `execution` part of a native configuration (#1795).
- 2.0.0, breaking for live runs of scripts that take closing prints: on a chart longer than its input, a bar stamped at the usual close that belongs to the day's last chart bar is refused unless the feed has said so with `closing_prints`, and the refusal names the setting. Without the setting a trade stamped there is in no bar of the chart when it comes after the run was told the time of the close. 1.16.0 took both into the day's last bar, for it kept that bar open until the next day (#1795).
- Added for live runs: `pineforge-live` takes a `request.security` whose timeframe comes from an input, by the rule of every other timeframe: not below the chart's, lookahead off, on closed bars. The library tells the timeframe once the run has begun, so `--input` counts. This needs a library generated anew by the paired converter. 1.16.0 refused every such request. A timeframe that the script works out on each bar stays refused. Each refusal comes before a ledger exists.
- Added for live runs: `pineforge-live` takes a `request.security` in every market. 1.16.0 took one only with session `24x7` and both time zones `UTC`. A requested period ends on its last bar by the hours of the market and by the run's list of days off and short days, as in a backtest. Name these days with `--syminfo session_holidays=20261225` and `--syminfo session_corrections=20261224=0930-1300`. The list can grow while a deployment runs, but a script with a request needs a short day in it before that day's last bar comes, and a day off before the last bar ahead of it. A day that the list leaves out stops the run at the next bar, with or without a request. One kind of period stays refused by name: in some hours with an extended close before a break its bar can end before it has traded, for example `"60"` on `1000-1200E1000-1205U1245-1500`.
- Added for live runs: `pineforge-live` takes a `varip` value in every market. 1.16.0 took it only with session `24x7` and both time zones `UTC`.
- Changed for live runs: with `--mode bars`, `pineforge-live` takes an `--input-tf` that is finer than `--script-tf` and divides it, for example one-minute bars under a 15-minute chart. The runner cuts the chart bars out of them, so trades, requests, `varip` values and orders on the close are those of a run on chart bars. 1.16.0 refused such a run.
- Added for live runs: `pineforge-live` takes a script that reads `barstate.ishistory`, `barstate.isrealtime`, `barstate.islast` or `barstate.islastconfirmedhistory` on the chart only, on closed bars and on trades, in every market. The warmup is history, and `barstate.islastconfirmedhistory` is true on its last bar. On every new bar `barstate.isrealtime` and `barstate.islast` are true and `barstate.ishistory` is false, so what a script does on the last bar it does on every new bar: a position that it closes there is closed on each of them. This needs a library generated anew by the paired converter. 1.16.0 refused a script that reads one of the last three and ran `barstate.ishistory` as true on new bars. A script whose request may read such a flag stays refused.
- Fixed for programs that feed a live run through the library: `barstate.ishistory` was true and `barstate.isrealtime` false on its new bars, and `barstate.islastconfirmedhistory` was true on each of them instead of on the last bar before them. Backtests are unchanged.
- Added: `pineforge-live --mode ticks` takes a script with `calc_on_every_tick = true` and calculates it on each trade as well as on the close of the bar. With `--mode bars` it is refused, and the message says why. 1.16.0 refused it in both modes.
- Added: `pineforge-live` takes a script with `use_bar_magnifier = true`, `calc_on_every_history_tick = true` or `fill_orders_on_standard_ohlc = true`; 1.16.0 refused all three. The first two work on history only, so new bars go without them. The warmup has history ticks and makes the trades of a backtest over the same bars. It runs without the bar magnifier, so with that switch its trades can differ from a backtest. The runner says so when it starts, and the report has the warning `bar_magnifier_not_live`.
- Changed: `strategy_stream_begin` takes a script with `calc_on_every_history_tick = true`. The bars given at the start have history ticks and live bars have none, and the run records the warning `PF-W1554`. 1.16.0 refused to begin the stream.
- Fixed: `pineforge-live` starts wherever a run over history starts, on charts of one or more months too. The market's calendar says where each bar begins and ends, and each bar that comes is checked against it. A bar of weeks or of several days may also carry the opening of its first day with trading. 1.16.0 refused closed bars up front when the chart's period does not divide the market's day evenly: 45, 120 and 240 minutes in New York, 60 minutes on `0930-1130,1300-1500`, 7 minutes on `24x7`. In a zone whose clock changes it took days and weeks only as `1D` and `1W`, and only as closed bars, and it refused months.
- Fixed: a live chart of days, weeks or months that is built from trades names each bar by the opening of its first day that trades, as a run over history does. 1.16.0 named it by the group's first date, also when the market was closed on it.
- Fixed: `pineforge-live --native-config` runs a C++ module on the bars of its own `input_tf`, for example five minutes, hours, days or months. 1.16.0 refused every `input_tf` but `"1"`, also that of the example in the native engine guide. When a bar of a module is missing, the run stops with the time of that bar and the status file reports the gap.
- Changed: `syminfo.session` holds the kind of session, `"regular"` or `"extended"`, as documented for Pine; it held the trading hours. `time()` and `time_close()` take `"regular"` as the symbol's trading hours and `"extended"` as no limit, so on an extended chart a filter built with `syminfo.session` now lets every bar through. As plain text both words gave `na` before.
- Added: a run can take the hours behind `"regular"` and `"extended"`, in the text keys `regular_hours` and `extended_hours`: `strategy_set_syminfo_string` for the chart, `strategy_set_symbol_facts` for a requested symbol. With them, `time()` and `time_close()` give `na` outside the hours of the word, on the symbol's holidays and after an early close, written into the text or given with `strategy_add_syminfo_session_correction`, and a week or a month begins with its first trading day. Without them both words read as above. The bundled runners pass both keys on (#1685).
- Changed: the record of another symbol gives its hours in `session` and their kind in `session_kind`, as the chart's does. `syminfo.session` inside the request reads the kind, and an empty text without one; in 1.16.0 it read the hours. A text in `session` that isn't hours is refused with a message; 1.16.0 took every text. So a program that gives the kind there, `"regular"` or `"extended"`, stops now: put it into `session_kind`.
- Changed: `session.ismarket` and the other session flags inside a request of minutes or hours of another symbol need that symbol's hours. Without them the run stops and names the symbol: give them in `session` of its record. In 1.16.0 such a symbol counted as open all day.
- Changed: every text and every number in a market's record counts: in the file of `PINEFORGE_SYMINFO`, in the `syminfo` of a symbol in `PINEFORGE_SYMBOL_FEEDS`, and in `runtime_overrides` of `scripts/run_strategy.py`. 1.16.0 left out the chart's own `type`, `ticker`, `currency`, `basecurrency`, `description` and `volumetype` in a docker run. If your file has such a field, a script that reads it now gets the file's value instead of the default, for example "stock" instead of "crypto" for `syminfo.type`, and its trades can change. `applied_runtime.syminfo` lists these fields, so the fingerprint of such a run changes too.
- Added: `pineforge-live --syminfo` takes the same fields as a backtest, among them `session_kind`, `regular_hours`, `extended_hours`, `pricescale`, `minmove`, `variable_tick_size`, `series_origin_ms` and `security_range_start_ms`. 1.16.0 refused them. A name that the runner doesn't know, such as `sector`, goes to the script, and a notice says so.
- Added: `strategy_set_syminfo_string` takes any name, such as `sector`, and a strategy reads the text with `get_syminfo_text(name)`; a name without a text is `na`. 1.16.0 returned -1 for every name it didn't know, so a misspelled name was reported there and is kept now. `mintick` and the other numbers and lists still return -1, and so does an unknown name in a program without the Pine layer.
- Fixed: inside a request of another symbol, `syminfo.mincontract`, `syminfo.pricescale` and every other number are that symbol's own, and `na` where its record has none. 1.16.0 gave the chart's.
- Changed: `strategy_set_symbol_facts` keeps every field with a name for the script. 1.16.0 refused a field that it didn't know.
- Changed: `time()` with a negative `timeframe_bars_back` past the last bar gives the time the session expects, and the search no longer stops at 100,000 bars.
- Fixed: `time()` and `time_close()` with a time zone and an empty session, such as `time("D", "", "America/New_York")`, read the symbol's usual hours in that zone, as if the call had written them. On a market round the clock the day then begins at midnight in New York, and so do its weeks and months; 1.16.0 ignored the zone and began them at midnight UTC. Such a call knows no days off and no early closes, also in the symbol's own zone. Hours with a night apart in front of the day, such as `1500-0500,0845-1345`, stay on the symbol's own clock, whatever zone the call names.
- Fixed: on a chart of days, weeks or months that the run joins from shorter bars, beside the exchange's daily bars with stamps at another time of the day (`strategy_set_native_security_feed`), `time()` with `bars_back` names the time that the other chart bar shows itself: `time("", bars_back = 1)` equals `time[1]`. 1.16.0 went by the stamps of the file. With days stamped at 19:00 beside the hours `1800-1700` a step back was an hour off on a chart of days and came to a Thursday on a chart of weeks, and a step ahead led into the same bar.
- Fixed: on a chart within the day that the run joins from shorter bars, a day can open late by the list of all trading days or by the stamp of its daily bar, such as at 10:15 beside `0930-1600`. Its chart bars still count from 9:30, and `time()` and `time_close()` with `bars_back` now name the times that these bars show. 1.16.0 counted from 10:15 there: on an hourly chart the step ahead from the last bar of the day before gave 10:15, and that bar opens at 9:30.
- Fixed: `time()` and `time_close()` with `timeframe_bars_back`, asked for a timeframe shorter than the chart's, give the chart bar that holds the time they come to, also where the first shorter bar of that chart bar is missing, and in front of and behind the data. On a chart of 60 minutes joined from bars of 30, without the one of 4:00, `time("30", timeframe_bars_back = 2)` on the bar of 5:00 is 4:00; 1.16.0 gave 3:00.
- Fixed: on a chart of weeks and on one within the day, `time()` and `time_close()` of several days with `timeframe_bars_back` name a counted period. `time("3D", timeframe_bars_back = 1)` goes three trading days back from the bar's own one and gives the opening of the period of three days that holds the day it comes to. Where a year ends with a shorter period, such a step can go past it. 1.16.0 named a week of the chart, and within the day the trading day before.
- Fixed: with a night ahead of the trading day, a weekly bar of the exchange that opens on the evening before a Friday off belongs to the week that it opens, also in a run that nobody told of the day off: `time("W")` is the bar's own time, and `time_close` and `time_close("W")` are the end of that week; 1.16.0 named the week before. In the same way a monthly bar that opens on the evening before a month's last day off belongs to the month that it opens.
- Fixed: `time()` and `time_close()` with a negative `bars_back` or `timeframe_bars_back` count over the pause between two trading dates that the list of all trading days gives as one day: behind the last bar of the first date comes the opening of the second. 1.16.0 named times in the pause, at which no bar opens, and with a midday break it left out an afternoon or a morning.
- Added: in a run that lists a day off (`session_holidays`), `time()` and `time_close()` of another bar count the bars that the data lack between two bars, by the usual hours and the listed dates, as with a list of all trading days. So list every holiday and every short day. 1.16.0 had no list of days off and took the next bar of the data there, apart from bars missing inside one trading day. A run without a listed day off still does.
- Added: the listed days also count for `last_bar_time` on a market that never closes, in a run with a forming last bar (`strategy_set_realtime_tail` with a horizon), and for the last week or month of a selected window of daily bars: it runs when all of its later dates are off.
- Added: on a date with hours of its own (`session_corrections`) every bar in minutes counts from that day's own opening and ends by its own close: the chart's bars that a run joins from shorter ones, the bars of a request and `timeframe.change()`, as `time()` does. With the hours 0930-1600 and one day of 1100-1600, `"240"` gives the bars of 11:00 and 15:00 on that day. A bar that comes beside these hours while the usual ones trade counts on the same grid. 1.16.0 had no such dates.
- Fixed: on the day the clocks go forward, intraday bars count the real hours since the local open; 1.16.0 was one hour off.
- Fixed: on the day when the clocks change, a chart whose symbol has hours that begin or end in the hour of the change now reads its `time_close` by the same rule as `time_close(timeframe.period, "<the same hours>")` in a script. 1.16.0 read the symbol's hours by the plain wall clock, so in spring the first bars of such a session had no closing time and in autumn bars before it had one. All other hours and days keep their values.
- Fixed: on the day when the clocks change, the trading day of hours that open close to that hour, such as `0030-2330` in New York, begins with its opening for the default `ta.vwap`, for the daily order limits (`strategy.risk`) and for `session.isfirstbar`, as it does in `time("D")` and in requests; in 1.16.0 the average and the limits began anew one hour late in autumn and one hour early in spring (#1795).
- Changed: a time zone file that is cut short stops the run, and the message names the zone and the file: install that file anew. 1.16.0 read such a zone as UTC without a word, in `hour(time, zone)` as well as for the symbol's and the chart's zone.
- Fixed: on a chart of a symbol without trading hours, in a time zone other than UTC, `time_close` ends the bar where `time_close(timeframe.period)` does; 1.16.0 counted from midnight UTC.
- Fixed: on hours without a close, such as `24x7` or `0000-0000:1234567`, in a time zone other than UTC, `time_tradingday` names the date by the exchange's clock and no longer the date in UTC. So does a script's run that is given no hours.
- Changed: `timeframe.change(tf)` is true where `time(tf)` shows a new opening, also on a chart with early and late bars. Where the run gives only the regular hours, a day, or several, begin with the first bar inside them; 1.16.0 had the day begin with the first early bar. With the chart's whole hours in the run's `session` and `session_kind` set to `extended` it still does. A run whose chart has bars outside those hours says so once in its diagnostics (`bars_outside_named_hours`).
- Fixed: `session.ispremarket` and `session.ispostmarket` begin and end with the symbol's `extended_hours`, and the first and the last bar of the day follow. 1.16.0 had 04:00 and 20:00 for every market; these stay where no such hours are given.
- Fixed: on a chart with early and late bars that gives its `regular_hours` beside the `session_kind` `extended`, `session.ismarket`, `session.ispremarket`, `session.ispostmarket`, `session.isfirstbar_regular` and `session.islastbar_regular` go by the regular hours. With `0400-2000` and `0930-1600` the market is open from the bar of 09:30 to that of 15:45 on 15 minutes, and on a short day the late trading begins with the early close. Give the `regular_hours` when you take over such a chart from 1.16.0, which was given the regular hours alone: without them every bar is in the market.
- Fixed: on a chart with early and late bars that has only the regular hours, a request of another symbol shows that symbol's early and late bars on the chart bar that ends with them; 1.16.0 showed them one chart bar late.
- Fixed: on a chart of days or weeks whose bars are stamped at midnight, with hours such as `0930-1600`, `request.security()` with `lookahead` on shows the last day or week of another symbol that has opened by then, as beside bars stamped at their openings: that of the same date, where both trade at the same hours. 1.16.0 gave the bar before it there, so `close[1]` of the day read the close of two days before. Beside hours with a night before the day that name their days, such as `1900-0745,0830-1320:23456`, Monday's bar shows the other symbol's Monday, if that one trades in the night as well. 1.16.0 showed its Friday there.
- Fixed: with `lookahead` on, a request of another symbol shows no day, week or month before that symbol's market opens, if the run has its hours (`session`). A share's day that is stamped with its date, at midnight UTC, shows from the opening on. On a chart round the clock 1.16.0 showed that day's last price from 00:00 on, hours ahead of its first trade. A week or a month whose first days were off opens with the first of that symbol's days on file, also if nobody told the run. A day that a file cuts at midnight UTC inside a session that didn't trade, such as Christmas, opens with the next session if the end of the bar before shows that. Whole days that are stamped at midnight while the market opens on the evening before, as with the hours `1800-1700`, show from that opening on, if the file gives the close of each (`time_close`).
- Fixed: on a chart of weeks, a request for another symbol's week without lookahead shows the last week that has ended when the chart's bar ends. In a week whose Friday is named as a day off the chart's bar ends on Thursday, and 1.16.0 showed the week of a market that was still trading.
- Fixed: on a chart with late bars, `request.security()` for a timeframe that is no multiple of the chart's and has bars of its own (`strategy_set_native_security_feed`), such as `"90"` on a 60-minute chart, shows on the first late bar what has closed by then. When the last trades before the close are missing, 1.16.0 showed an earlier bar there, until the next day's first chart bar.
- Fixed: a file can go on behind an early close, whether `session_corrections` or the list of all trading days (`symbol_calendar_days`) names that close. The chart bar that reaches it now ends every requested bar that opened before it, and the length of the requested bar says which later rows it holds: one of whole hours has all rows of its hours; a day, a week, a month and lengths such as 30, 45 or 90 minutes have only those from before the close. Arrays go by the same rule. A chart bar behind such a close has its full length for `time_close`. 1.16.0 had only the list of all trading days. There a requested day came with a later chart bar and held every row of the date.
- Fixed: `session.ispremarket` is right for a session that ends at `0000`; 1.16.0 always gave false.
- Fixed: in an hourly request, bars before the day's open now form full hours; 1.16.0 ended each such hour after its first bar.
- Fixed: the hours after the day's close are full hours, too, and end with the close of their last chart bar, as in `request.security(syminfo.tickerid, "60", close)` on a 15-minute chart with the hours `0100-0300` and bars until 05:00; 1.16.0 ended each of them after its first bar (#1616).
- Changed: on a live chart of several days, such as 3D, the next bar's time counts from the open of the next session; 1.16.0 added 24 hours.
- Fixed: a live run that joins a chart of several days from shorter bars, such as `3D` from 30-minute bars, opens its bars on the days on which a backtest opens them. 1.16.0 counted every date there, also those without trading. A first period that opened before the loaded bars is no bar of the chart, as in a backtest. 1.16.0 drew it in a live run.
- Changed: `run_strategy.py` stops with a reason when `trade_start_time_ms` is a fraction or `True`; 1.16.0 made a whole number of it.
- Added: `request.security()` for a timeframe shorter than the chart's, written in the script or worked out while it runs, reads the data supplied for exactly that timeframe (`strategy_set_native_security_feed`), also on a chart that has no finer bars. With lookahead off it is the last of these bars that closes in the chart bar: a week that goes on in the next month belongs to that month. 1.16.0 refused such a request where the run held no finer bars.
- Changed: data supplied for exactly the chart's own timeframe (`strategy_set_native_security_feed`) is now used when `request.security()` asks for that timeframe. In front of such data, behind them and at a bar missing within the day the chart bar reads itself. 1.16.0 used the chart's prices on a chart run from its own bars and for a timeframe that the script chose while it ran. A request shorter than the chart's bars has bars of the run's finer rows in these places; without such rows it keeps its last value.
- Fixed: a requested week, two weeks or month inside which the exchange's own daily bars (`strategy_set_native_security_feed`) begin is one bar, if the list of all trading days names a day in it that is on file. 1.16.0 ended it with the last day in front of the file and began another one with the first day on file, so on that last day a `"W"` request showed a week that was not over.
- Added: session text also knows `S` (a pause inside the session), `E` (a later close, which lengthens the last bar), `F` (so many days before the trading date, as in `1700F-1900:2`, whose Monday opens on Sunday at 17:00 and closes on Monday at 19:00) and `#` (other hours from a date on, as in `0900-1100#20200101/0900-1130`); 1.16.0 refused them. A part that can't be read, as in `0900-1100#20200101/0900-11oo`, refuses the run, for another symbol's hours as well, and the message names it. A date without hours is closed: `0900-1100#20200101/#20200103/0900-1100`.
- Changed: the range of a script's run (`strategy_set_selected_window_v1`), and a plan of a run (`plan_selected_primary`, `pf_plan_selected_primary_v1`), may start and end inside a bar, and a chart of every timeframe can have one; 1.16.0 refused a cut bar and every chart of days, weeks or months. The bar that the start cuts is the last warm-up bar. A native run took a start inside a bar and such charts already.
- Changed: the last chart bar of a script's run is calculated only when it is over, on every timeframe, with and without a range. 1.16.0 calculated an unfinished last day, week, month or bar of several days from the rows that were there, and left out an unfinished bar of minutes, even when a short day had ended it. A bar is over when its rows reach the end of its trading by the market's hours (a Saturday that these leave out ends at their usual close), when the holidays, short days or calendar given to the run leave no trading in it behind the last row, or when the chart's own bar or a later one was handed in. So a run on smaller bars needs all rows of its last chart bar.
- Changed: where the data of a run end with a print stamped exactly at the close, for example 16:00 for `0930-1600`, a chart built from finer bars whose bars end at the close, such as 5, 15 or 30 minutes, plays that print as its last bar, with a range too. `barstate.islast` and `last_bar_index` name that bar. 1.16.0 left it out.
- Added: `series_end_ms`, set with `strategy_set_syminfo_metadata`, ends a run over history with the chart bar that opens last at or before that moment, and takes this bar whole. Hand in all rows: those behind that bar are not part of the run. 1.16.0 ignores the setting. There a run ends only where its rows end, and a chart joined from smaller bars then ends with a part of its last bar.
- Fixed: `scripts/run_strategy.py` cut the price file where the range of a recorded trade list ends, also inside the last chart bar. A chart that is joined from a finer price file now gets the whole file, and the engine gets the end as `series_end_ms`, so the last bar is whole. In 1.16.0 the script calculated a last day, week or month from a part of its rows and left out such a last bar of minutes.
- Added: a requested symbol's whole trading calendar can be set in one call: `strategy_set_symbol_facts` takes the field `session_calendar` with one `open_ms,close_ms` line per trading day.

### Matrices

- Changed: the checks of a matrix (symmetric, identity and so on) allow each number to differ by at most 0.0000000001; 1.16.0 allowed more for large numbers. Inverses and powers of a matrix with missing or infinite values follow new rules too.
- Changed: a matrix other than a float one keeps its column count without rows: `matrix.columns()` of `matrix.new<int>(0, 5)` is 5, and one whose last row is removed stays 0 x 2, so a later `matrix.add_row()` adds a row of that width; 1.16.0 gave 0 columns in both cases. Removing the last column (2 x 0), and both removals on a float matrix, already kept the other size in 1.16.0.
- Changed: eigenvalues and eigenvectors now follow a fixed order, sign and length. The rank of a matrix with more rows than columns, and the eigenvalues or eigenvectors of a matrix with a missing or infinite cell, now stop the run.
- Changed: `matrix.new<int>`: `matrix.get` now returns `na` for cell `(0,0)` of `matrix.new<int>(1,1)`; 1.16.0 returned `0`.
- Changed: `matrix.det`: a float matrix with diagonal `[1e-12, 1e12]` and zeros elsewhere now gives `0`; 1.16.0 gave `1`.
- Changed: `matrix.inv`: a matrix whose determinant is below about `1e-11` in size, such as `[[1e-12]]` or `[[9.9e-12]]`, now stops the run with `pine_matrix_error`, `singular_matrix`; `[[1.01e-11]]` still inverts. 1.16.0 inverted `[[1e-12]]` to `[[1e12]]`.
- Changed: `matrix.reshape`: reshaping the integer row `[7,8]` to 1×3 or 1×1 now stops the run with `pine_matrix_error`, `element_count_mismatch`; 1.16.0 gave `[7,8,0]` for 1×3 and `[7]` for 1×1.
- Changed: `matrix.add_row`: inserting `[7,8]` at row 0 of `matrix.new<int>(0,3)` now stops the run with `pine_matrix_error`, `values_size_mismatch`; 1.16.0 made a 1×2 matrix with the row `[7,8]`.
- Changed: `matrix.add_col` can add the first column to an empty matrix, and `matrix.add_row` the first row to an empty float matrix, of any length; 1.16.0 stopped the run.
- Fixed: two matrices whose sizes don't fit stop the run with `pine_matrix_error`. `matrix.mult` needs as many rows in the second matrix, or elements in the array, as the first one has columns; `matrix.sum` and `matrix.diff` need the same number of rows and of columns. In 1.16.0 `matrix.mult` and `matrix.diff` read memory outside the smaller matrix (#1793).
- Fixed: a row or column index outside a float matrix stops the run with `pine_matrix_error`, `row_index_out_of_range` or `column_index_out_of_range`, in `matrix.get`, `matrix.set`, `matrix.row`, `matrix.col`, `matrix.add_row`, `matrix.add_col`, `matrix.remove_row`, `matrix.remove_col`, `matrix.swap_rows`, `matrix.swap_columns`, `matrix.submatrix` and `matrix.sort`. 1.16.0 read or wrote memory outside the matrix, and a removal past the end took the last row or column.
- Fixed: `matrix.mode`, `matrix.min`, `matrix.max` and `matrix.avg` leave missing cells out, wherever they stand, and give `na` when no cell holds a number. In 1.16.0 `matrix.avg` gave `na`, `matrix.mode` gave `na` when the first cell was missing, and the lowest and highest cell depended on the processor. An infinite cell counts for `matrix.mode` only, and `matrix.det` calculates with it (#1762).
- Fixed: `matrix.rank` reads only as many columns as the matrix has rows, only an exact 0 counts as zero, and a missing cell counts as not zero. `[1, 2, 3; 2, 4, 7]` gives 1; 1.16.0 gave 2, and always 0 with a missing or infinite cell (#1769).
- Fixed: `matrix.sort` puts missing cells last in ascending order, and rows with equal cells keep their order; descending order is the whole of that read backwards. In 1.16.0 one missing cell could leave the rows unsorted or stand at the wrong end, and from 17 rows on equal rows could come out in any order (#1762).
- Fixed: `matrix.is_stochastic` asks only that every row adds up to 1, to within `1e-10`: a cell may be below zero, a missing or infinite cell adds nothing, and a running sum within `1e-10` of zero is set to zero. In 1.16.0 the row `[1e-10, 1]`, a cell below `-1e-10` and an infinite cell gave `false`, and a row with a missing cell always passed (#1787).
- Fixed: `matrix.pinv` of a matrix that is singular up to rounding leaves the rounding out: a singular value counts only when it is greater than the largest one times the longer side times 2^-52. `[1, 1; 1, 1.0000000000000013]` gives 0.25 in every cell; 1.16.0 gave cells near 1e15 (#1790).
- Fixed: `matrix.mult` adds the products of a cell one after the other, in the order of the row. 1.16.0 could add them in another order, depending on the sizes and the processor: a row of 20 cells that begins with `1e16, 1, -1e16, 1` and goes on with zeros, times 20 rows of `[1, 1]`, gives `[1, 1]`, and gave `[2, 2]` on x86-64 (#1791).
- Changed: `matrix.pinv` of a matrix `m` that isn't square is its transpose times the inverse of `m × mᵀ`, where that inverse exists. This can change the last digits. With more rows than columns only rounding gives `m × mᵀ` an inverse, which happens with large cells, and the result is coarse then: for `[50000.1, 1200.7; 48000.3, 1100.9; 51000.9, 1300.2]` the first cell is 0.0000381, although 0.0000342 is exact. The product `m × mᵀ` counts as a matrix. So a script stops with `Matrix is too large. Maximum size of the matrix is 100000 elements.` if `m` isn't square and has more than 316 rows, also with two columns; 1.16.0 gave a result.
- Changed: `matrix.pow` multiplies by squares, which can change the last digits of a power from 3 on. `matrix.pinv` of a square matrix that isn't singular is its plain inverse; for the diagonal `[1e200, 1]` 1.16.0 gave 0 in place of the 1. With a missing or infinite cell the result has its full size, where 1.16.0 gave an empty matrix. `matrix.det` is 0 for a singular matrix also when a cell is missing; 1.16.0 gave `na` (#1762).

### Text formatting

- Changed: in C++, `str_format` and `str_format_values` stop with `pine_invalid_argument` where 1.16.0 gave the pattern or the text back as it stood: with the rule `unparseable` for a pattern that can't be read, such as `"a{"`, `"{x}"` or `"{9223372036854775808}"`, and with `unsupported_combination` for a text under `{0,number}` or `{0,date}`. A converted script stops with `pine_string_error` in these cases.
- 2.0.0, breaking for Pine scripts: `str.format_time()` now reads every pattern letter, such as `EEE` for `Sun`, `MMM` for `Feb`, `H` and `h` for the hour and `a` for `AM` or `PM`. It writes a time zone's own names with `z` and `zzzz`, for example `CST` and `Central Standard Time`. A letter without a meaning stops the run, so words in a pattern need quotes, as in `yyyy-MM-dd'T'HH:mm`. A `%` stands as it is. 1.16.0 knew only `yyyy`, `MM`, `dd`, `HH`, `mm`, `ss` and `Z`, printed other letters as they stood, and read `%b` as a format code of the C library.
- Changed: `str.format_time`: the unmatched quote in `str.format_time(0,"yyyy'","UTC")` now stops the run with `pine_invalid_argument`, `unparseable`; 1.16.0 returned `"1970'"`.
- Fixed: `str.match()` gives the whole piece of text that fits the pattern, also when the pattern has round brackets. 1.16.0 gave only the part inside the first pair, and an empty text when that pair took part in nothing (#1786).
- Changed: `str.split` with an empty separator gives one part for each character; it gave the whole text as one part (#1723).
- Changed: `str.tostring(x, format.mintick)` rounds to the smallest unit of the price scale, then to the tick, and has as many places as the scale. On a tick of 0.25 and a scale of 100, 1.5 is `1.50`; 1.16.0 printed `1.5`. On a tick of 1/64, 0.25 is `0.2`. On a tick of 5 or 10 a whole number stays as it is. In C++, `str_tostring` and `pine_str_tostring` take the scale as a last argument; without it the scale follows from the tick.
- Changed: `format.mintick` writes a negative number that rounds to zero as `0.00`; 1.16.0 wrote `-0.00`. A very large price has its own digits, `1234567890123456.80` and not `1234567890123456.75`, and no price has more than 2^63 price units (#1772).
- Changed: a number's text has every digit the number needs, up to 17, however many places its pattern has; 1.16.0 stopped after 16 (#1767).
- Changed: `str.tostring(x)` without a pattern rounds its tenth place by the number's exact value, and an exact half goes to the even digit; 1.16.0 rounded the written digits, a half up (#1767).
- Changed: `str.tostring(x)` without a pattern writes a number from 10^21 on with an exponent, `1E21`, and one of 10^-21 and less, `1E-21`; 1.16.0 wrote `0` for the small one. Whole numbers from 2^58 on end in one or more zeros (#1767).
- Changed: `str.tostring(x, format.percent)` writes two places: `50.00%`, not `50%`. A missing number is `NaN%` (#1772).
- Changed: `format.volume` writes up to three places from a thousand on: `1.005K`; 1.16.0 wrote `1.01K` (#1772).
- Changed: a number pattern is read whole: text and quotes around the digits, zeros in front of the point, the size of a group, a second half for numbers below zero, `%` and `‰` anywhere, an exponent. 1.16.0 read `#`, `0`, `,`, the point and one `%`, and dropped the rest (#1772).
- Changed: with a `%` in its pattern `str.tostring` rounds the number's exact value, and `str.format` does so always, an exact half to the even digit: `{0,number,percent}` of 0.125 is `12%`; 1.16.0 wrote `13%` (#1772).
- Added: `<pineforge/source/pine_math.hpp>` with `pine_asin`, `pine_acos`, `pine_atan` and `pine_log10`, which end in the same digit on every machine. The C++ made of a Pine script calls them (#1767).
- Added: `pine_cos` and `pine_tan` in the same header give the double nearest to the exact value; the C library can be one step off, as for `cos(1.31)`. A code generator has to call them.
- Changed: `str.format` prints an infinite value as the infinity sign (U+221E), with a minus sign in front when it is negative; 1.16.0 printed `Infinity` or `-Infinity`.
- Changed: in C++, `str_format` and `str_format_values` read an argument number of ten or more digits by its value, so `{0000000000}` is `{0}`; 1.16.0 printed such a placeholder as written.
- Added: in C++, `str_format_values` writes dates and times: `{0,date}` and `{0,time}` in the styles `short`, `medium`, `long` and `full`, or in a pattern of your own such as `{0,date,yyyy-MM-dd}`, in UTC. 1.16.0 stopped at the first and gave the second back as it stood.

### Other repairs for native hosts

- Fixed: an order that a program sends at a bar's opening or at a corner of the bar, behind a fill for example, can trade on all that is left of the bar. On a chart without smaller bars 1.16.0 let it wait until the bar's last way, so a stop sent right behind a purchase at the open was not met on the way down. On a bar that opens at 0, falls to -2, rises to 3 and closes at 1, with a stop at -1 and a target at 2, the position closes at -1; it closed at 3. In a run fed with single trades, an order at a price that the program sends when a bar opens can trade at the very trade that opens the bar; 1.16.0 let it wait for the next one: a take profit at 2 with the trades 3 and 2.2 sells at 3, it sold at 2.2.
- Added: `native_order::Request::fill_priority` sets the turn of a native market order: `open` in the round of an opening, `path` in every other round. The lower number trades first, whether it buys or sells; equal numbers keep the order in which they were sent.
- Added: native orders that name the same number in `native_order::Request::batch` (C: `pf_native_request_v1::batch`) are one batch. They have their turn together, the lowest number first, and the program hears of their fills after the last one. An order without a number still has its turn alone, and the program hears of its fill before the next order trades. This also holds for a program built on `PineStrategyHost`, beside the calls of its script.
- Added: a C++ host whose `on_native_tick` does nothing can say so with `declare_native_tick_hook(false)`, and a run fed with single trades saves a call for each of them; its results stay the same. A C host says it by leaving `on_tick` unset.
- Added: a native program can choose what it calculates on besides the bar's close, and join the choices with `|`: each fill (`NativeCalculationTrigger::EachFill`, the same as `BarCloseAndFills`), each stop of the bar's way that had fills (`EachStopWithFills`) and each price point (`EachPoint`), or each price point but the one where the bar closes (`EachPointBeforeClose`). `EveryModeledPoint` is `EachFill` with `EachPoint`. In C: `PF_NATIVE_CALC_TRIGGER_EACH_FILL`, `PF_NATIVE_CALC_TRIGGER_EACH_STOP_WITH_FILLS`, `PF_NATIVE_CALC_TRIGGER_EACH_POINT` and `PF_NATIVE_CALC_TRIGGER_EACH_POINT_BEFORE_CLOSE`.
- Changed: the `NativeRunSpec` of a script's run says what the script does: `EachStopWithFills` with `calc_on_order_fills`, `EachPointBeforeClose` with `calc_on_every_history_tick` in a run over history, and `AfterCalculation` with `process_orders_on_close`, also beside history ticks. 1.16.0 named `BarCloseAndFills` and `EveryModeledPoint`, and left `AfterCalculation` out beside history ticks. A program that takes the spec over calculates and trades at the same moments. `native_recalculation_count()` of a script counts its calculations, not its fills.
- Added for native hosts: `NativeRunSpec::order_rules` holds settings for what brokers do differently: what a limit or a trail counts, from where a bar's way goes on behind a limit that needed extra ticks, what a fill does in a group, when the money is asked (with `money_at_call` at the order's call, otherwise at its fill), when a margin call trades and how much it sells, what a risk limit does to later orders, whether a market order trades within the bar in which it is sent, whether orders trade at a chart bar's own open and close where its smaller bars have others, and whether orders at a price trade on the close. Each is off by default. A script's run sets them for itself; a native program can switch on any of them. In C the word `order_rules` holds a bit for each (`pf_native_order_rule_e`) and counts with `PF_NATIVE_SPEC_EXT_ORDER_RULES`. `native_run_spec.hpp` describes each one.
- Added: a C++ host can override `on_native_print_end`. It is called once behind the fills of a price and their notices, before the next price. A price without a fill makes no call.
- Added: `native_order_events` gives a C++ host the commands of its orders in the order of its calls, with an acknowledgement of its own (`native_acknowledge_order_events`). `native_visit_events` goes through the event list without copying it.
- Added for native C++ hosts: `NativePrecommitRows` and `visit_current_execution_profits` lend the profits of the closed rows instead of copying them; `configure_native_shared` shares the run's settings instead of copying them; `native_order_event_window_start` gives the first order command that is still kept.
- Added: a C host can set the points of its report itself, with `PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS` and `strategy_native_mark_report_point_v1`; in 1.16.0 only a C++ host could.
- Added: with `NativeRunSpec::ten_digit_money` (in C the field of that name, with `PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY`) a native run reckons as a Pine run does: money counts to ten significant digits, never coarser than one unit of the currency, a size is its count of 0.00000001 units times 0.00000001, gains and losses are added up apart, a fill with slippage on a price grid is a whole count of ticks times the tick, and what is held counts at the nearest tick of each price. Without it no money is rounded and a price counts as it is, as in 1.16.0, and a size is the `double` next to its decimal. See *How the account reckons* in the [native engine guide](docs/pages/native-engine.md).
- Changed for native hosts: a margin call also sells for what it costs itself: its fee, and what its price loses to the run's slippage and price grid, or to the price that the program names in `resolve_execution_terms` (C: `on_execution_terms`). The program is asked for that price once for each call, before the units are fixed and the order is accepted. 1.16.0 sold for the missing margin alone, so a call can be larger now. The cost alone never makes a call. To leave it out, set `NativeMarginModel::margin_call_covers_cost` to `false` (in C the field of that name, with `PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST`).
- Added for native hosts: with `NativeOrderRules::account_closes_wait` (in C the bit `PF_NATIVE_ORDER_RULE_ACCOUNT_CLOSES_WAIT` of `order_rules`) what the account sends of its own waits for its turn: a margin call, and the close of a risk limit with `NativeRiskAction::FlattenAndBlock`. Without it each trades at the price at which the account finds the shortage or the breach. The turn comes where the bar's way goes on from that price, at the next opening or print, or behind the closing calculation, whichever is first. There the order goes behind all orders that waited when it was sent, and ahead of those that are sent later. If the newest of them names its batch (`Request::batch`), it is one of that batch. A margin call trades the units of the look that found the shortage, also if the money has recovered since. It keeps these units, and the close of a limit keeps its own: what isn't held any more at their turn opens the other side. Above the highest price that the equity of that look carries a margin call is refused with `MatchRejectReason::InitialMargin`, and the next look counts anew. The close of a limit has no highest price, and it takes the place of a margin call that waits. Only the close of `max_consecutive_loss_days` stands beside such a call, and beside the close of another limit. See *A margin call that waits* and *A close that waits* in the [native engine guide](docs/pages/native-engine.md).
- Added for native hosts: a program can have its risk limits measured as a Pine script's are, with three words of `NativeOrderRules`, each off by default. With `day_loss_at_each_price` (in C the bit `PF_NATIVE_ORDER_RULE_DAY_LOSS_AT_EACH_PRICE` of `order_rules`) the loss of a day is asked at every price at which the account looks, not only at the opening of a bar, behind each fill and at the closing calculation, and the day begins with the equity behind the orders of its opening. With `drawdown_behind_closes` (`PF_NATIVE_ORDER_RULE_DRAWDOWN_BEHIND_CLOSES`) the drawdown is asked behind each fill that closes units, and nowhere else. With `loss_days_count_open` (`PF_NATIVE_ORDER_RULE_LOSS_DAYS_COUNT_OPEN`) a day is lost if the account is worth less at its end than at the end of the day before, open lots included. See *Measured otherwise* in the [native engine guide](docs/pages/native-engine.md).
- Added for native hosts: with `NativeOrderRules::fills_told_at_next_price` (in C the bit `PF_NATIVE_ORDER_RULE_FILLS_TOLD_AT_NEXT_PRICE` of `order_rules`) a program hears of the fills on the way of a bar at the bar's next price, its high, low or close, as a Pine script with `calc_on_order_fills` calculates there. The orders still trade on the way, each at its own price. What the program sends starts from the price at which it hears, and the account looks for a margin call there. Without it the program hears of each fill where it happens, as in 1.16.0.
- Fixed for native hosts: a margin call no longer sells one step too few because of the last bits of its sums. With 100 units at a price of 0.1, their whole value required, an equity of `97 * 0.1` and a step of 1 it sells 3; 1.16.0 sold 2, and with other numbers sent a second call for the last step. A shortage that lies no more than four last bits of the larger sum, the money required or the equity, below a whole step counts as that step.
- Fixed: a native close that takes its price from the fill of its entry (`native_order::FromOwnerFill`, C: `PF_NATIVE_ANCHOR_FROM_OWNER_FILL`) can stand below zero; in 1.16.0 the run stopped. One whose price is no finite number ends alone, with `UnsupportedRelation` (C: `PF_NATIVE_CANCEL_UNSUPPORTED_RELATION`), and the run goes on.
- Changed: where a break splits the hours into a day and a night part, a trading day counts in the week and the month in which its last part closes, whichever part is written first. With `0845-1345,1500-0500` a week holds the same bars as in 1.16.0, and the interval told with it goes from the opening of its first trading day to that of the next week's: Monday 08:45 to Monday 08:45, where 1.16.0 told Sunday to Sunday. With the evening part first, as in `1900-2300,0900-1500`, Friday's evening belongs to Monday; 1.16.0 made a day of its own of it. A program's day, week or month that begins with that Monday opens on Friday's evening only if that has a bar, otherwise on Sunday's as in 1.16.0.
- Changed: on hours with a day part first, a night part over midnight behind it and named days, such as `0845-1345,1500-0500:23456`, a native run whose own bars are weeks or months counts Friday's day, whose night ends on Saturday, to the week and the month of that Saturday, as a declared series does; 1.16.0 counted it to those of the Monday behind it, so its weeks went from Friday to Thursday's night. Weekly bars handed over for such hours stand on Monday's opening; in 1.16.0 they had to stand on Friday's.
- Changed: in a native run with `QuantizeFillsAndTriggers`, with either rounding, the way of a bar that moves in a trail's favour no longer ends that trail. With the stop one tick or less behind the best price, 1.16.0 could close on such a way right behind the trail's own start, and with `Directional` also right behind the fill of another order.
- Changed: an order of a native program that a fill of its `Reduce` group leaves with less than 0.00000001 units ends with that fill, with `CancelReason::Group` (C: `PF_NATIVE_CANCEL_GROUP`); 1.16.0 kept it waiting for that rest.
- Fixed: `trail_state` (C: `strategy_native_trail_state_v1`) gives the level of a trailing stop on the right side of its best price also right after the price has moved, right after a replace that keeps the trail's state, while it waits for its entry, and while none of its own lots is held but another one is; 1.16.0 gave it on the wrong side there. After a replace that keeps the state it counts the first price of a bar as soon as the program asks. While it waits for an order that doesn't name its side, or that opens nothing, `current_level` is NaN.
- Changed for native hosts: in a run fed with single trades, the trade at which the next lot of a cohort opens counts for the best price of a running trail that closes the cohort (`native_order::BindCohort`), whichever side the lot is on; 1.16.0 counted from the next trade on. With a best price of 102 before, a distance of 1 and a lot bought at 105, the trades 104.5, 104 and 103 sell at 104; 1.16.0 sold at 103. On bars nothing changes by this. As before, the trail keeps its start and its best price while nothing of the cohort is held, and no price counts in that time. A trail that the program moves on a bar's way, with a replace that keeps its state, counts the prices on the rest of that way; 1.16.0 left them out until the next corner. With a best price of 106 and a distance of 5, a trail that is moved in the notice of a lot bought at 112, on the way from 114 to 100, counts the price of the next order there, 111, and sells at 106; 1.16.0 sold at 101.
- Changed for native hosts: a trail with a distance of zero that gets its cohort's next lot on the way of a bar no longer goes ahead of a younger stop or trail at whose price it first looks; 1.16.0 sold by the trail, at the same price. With a best price of 109, a lot bought at 111 on the way from 117 to 109 and a younger trail one point behind, the younger one sells at 110.
- Changed: in a native run fed with single trades, a limit that an earlier price has fallen short of trades at its own price when a later one jumps over it; 1.16.0 gave it the later price. The first trade of a bar counts as such a price. One that opens a bar, or is the first that the limit meets, still fills it at the better price. With `limit_fill_penetration_ticks` the trade that brings the distance counts as such a later one: a sell limit at 4, sent at 5 with a distance of 2, sells at 4 on the trades 5 and 6; 1.16.0 sold at 6.
- Fixed: an override that is refused before a run no longer removes the valid ones set earlier.
- Changed: a finer bar that the host hands over gives its own four turning points, whatever samples are set; where a chart bar held just one, 1.16.0 took the set samples.
- Added: `NativeRunSpec::walk_still_sub_bars` (in C the bit `PF_NATIVE_SPEC_OPTIONAL_WALK_STILL_SUB_BARS` of `optional_mask`) has a finer bar that traded nothing at one price walked like any other: open, both extremes, close. Without it such a bar stays one point, as in 1.16.0.
- Added: `NativeRunSpec::series_on_chart_grid` (in C the bit `PF_NATIVE_SPEC_OPTIONAL_SERIES_ON_CHART_GRID` of `optional_mask`) gives the bars of a program's declared series the grid of a chart, as a compiled strategy's requests have it: the trading hours cut none of them, and a week or a month can open at a time without a trade. Without it the hours end them, as in 1.16.0.
- Added: `NativeRunSpec::calculate_unfinished_period` (in C the bit `PF_NATIVE_SPEC_OPTIONAL_CALCULATE_UNFINISHED_PERIOD` of `optional_mask`) has a batch whose bars end inside a chart period calculate that period once, at the end, with the bars there are. Without it a program sees whole periods only, as in 1.16.0.
- Added: the bit `PF_NATIVE_SPEC_OPTIONAL_EXACT_WAYPOINT_EXECUTION` of `optional_mask` sets `NativeRunSpec::exact_waypoint_execution` from C: a market order that waits inside a bar trades at the next of the bar's four prices.
- Changed: `current_sub_bar_count` is the number of input bars that really made the bar.
- Fixed: the last bar of a day ends where the next day begins, also when the chart's period does not fit into the day, such as `7` or `300` on a market that never closes. In 1.16.0 an order that a C++ strategy placed on that bar filled one bar late, and a live run on trades, of a converted script too, counted the next day's first trades into it. The native calendar functions name the next day's open as the end of such a bar.
- Fixed: on a market that never closes and whose time zone changes its clocks, a requested series and `timeframe.change` count their minutes and seconds from the local midnight, as the chart's own bars and `time()` do. In 1.16.0 they had bars of other times from the evening before the change to the end of the day, for example a 240-minute bar of three hours in New York on 8 March 2025.
- Fixed: with the hours `1700-1700`, too, `request.security(syminfo.tickerid, "240", close)` and `timeframe.change("240")` have the same bars as `time("240")` and `time_close("240")` when the clocks change, in spring and in autumn. The bars count from the opening at 17:00, and the last one ends at the next opening (#1073).
- Fixed: while closed trades are sent out one by one, the notice can read the close cause of the row just sent; 1.16.0 gave -1.
- Fixed: native calendar functions give the right last close of a month for a symbol that trades only on Saturdays, keep weekly input valid until the first open that can trade, and read the time zone data once per call.
- Changed: with hours that name no days, the next opening that a native program reads at the last bar of a week is now that of the next session, Sunday or Monday, and no longer that of a Saturday session.
- Changed: in a native run with risk limits, the day's fill count (`native_risk_state()`, in C `strategy_native_risk_state_v1`) has already moved to the new day when `on_native_bar_open` (in C `on_bar_open`) is called; 1.16.0 moved it after the call.
- Changed: where the finer bars of a chart bar end at another price than the chart bar's own close, the event list (`native_events()`) has a price point at that close, before the calculation; 1.16.0 had none there.
- Fixed for native hosts: `path_phase` names a corner of a finer bar by its place on the way (`NativePathPhase`). 1.16.0 went by its price, so a finer bar that traded at one price could say `High` twice and never `Low`. No order moves by this.
- 2.0.0, breaking for native hosts: a series with bars of its own (`authoritative_bars`) is refused at setup when a price in them is not a finite number. Leave that bar out; 1.16.0 took it.
- Changed: finer bars that a C++ program hands over in `IntrabarPath::lower_tf` need not divide the chart's timeframe, for example 2-minute bars on a 15-minute chart; 1.16.0 refused the run.
- Changed: the helper in `source/magnifier_intrabars.hpp` that prepares finer bars returns finer bars only and leaves out minutes outside the session. 1.16.0 added a row for the chart bar's open or close where a finer bar crosses the edge of the chart bar, and returned the input unchanged if a finer bar fell wholly outside the session.
- Changed: settings that make no sense are refused with a reason: a missing or infinite `bar_index_offset`, a missing, infinite or negative `symbol_calendar_days`, a negative slippage and an unknown number for `commission_type`. 1.16.0 took the offset and the slippage as zero, dropped the calendar and charged a percent fee. For the same, give 0 for the offset and the slippage, leave the calendar out and name the percent fee.
- Changed for native hosts: the text of a refusal can say more than in 1.16.0; its code is the same. Compare codes, not texts.
- Changed: in a price table (`strategy_set_syminfo_tick_table`) every tick is checked alone, so 0.02 and 0.05 can stand in one table; 1.16.0 stopped a Pine run unless every tick was a multiple of the smallest one.
- Changed: in C, `strategy_native_working_len_v1` and `strategy_native_open_lot_count_v1` put the labels and comments of their rows in a temporary file, and return a negative status when none can be opened; 1.16.0 kept them in memory. Compare texts, not pointers: two reads of one text can give different pointers.
- Changed: with bounded memory tables (`strategy_set_scratch_tables_v1`), an order's id may be longer than 64 bytes; 1.16.0 stopped the run.
- Changed: in C++, `ta::Range` gives a value only after a full length of present values, and a missing value in between no longer clears the earlier ones; 1.16.0 started again after a missing value and gave a value before the length was full. `ta::Mom` and `ta::ROC` skip an infinite value as they skip a missing one; 1.16.0 counted it.
- Changed: in C++, an infinite high makes `ta::SAR`, `ta::AccDist`, `ta::WAD`, `ta::WVAD` and `ta::III` skip the whole bar, while `ta::PivotPointLevels` skips only the high. After an infinite close, `ta::TR(true)` gives the bar's own high minus its low. 1.16.0 calculated with the infinite value.
- Changed: in C++, a length of plus infinity for an indicator that reads its length once, at the first call, such as `source::PineEma`, stops the run as a missing length does; 1.16.0 calculated with a length of 2,147,483,647.
- Changed: in C++, `ta::Highest`, `ta::Lowest`, `ta::HighestBars`, `ta::LowestBars`, `ta::Stoch` and `ta::WPR` always read the last `length` values they were given and leave a missing one out, as a script's calls already did in 1.16.0. On `5, 2, na, 1` the highest of three is 5 on the last two calls; there 1.16.0 gave `na` and 1 unless the object was built with `ta::ExtremeWindow::CallWindow`. Of equal values the newest gives the offset; 1.16.0 took the oldest, except in the first full window. (#1224, #1329)
- Changed: in C++, `ta::WMA`, `ta::HMA`, `ta::Dev`, `ta::CCI`, `ta::RCI`, `ta::PivotHigh` and `ta::PivotLow` treat a missing value as the calls of a script do; only `ta::RCI` still gives `na` on the bar itself. Where a bar is set with `ta::BarContextScope`, as the engine does inside a request, they follow the chart's bars as well, and so do `ta::Change`, `ta::SWMA`, `ta::ALMA`, `ta::PercentRank`, `ta::Linreg` and `ta::COG`; a second `compute()` on one bar then replaces the first. Without a bar set, every `compute()` is a bar of its own, as before.
- Added: in C++, `ta::BarContextScope` takes the close of the bar before as an optional third argument, and `ta::previous_bar_close()` reads it. `ta::ATR`, `ta::TR`, `ta::DMI`, `ta::KC`, `ta::KCW` and `ta::Supertrend` use it after skipped bars and at a first call on a later bar. Inside a request the engine hands it over; without it they keep the close of their own last call.
- Added: in C++, `source::SeriesPivotHigh` and `source::SeriesPivotLow` take `leftbars` and `rightbars` with every call; `PINEFORGE_HAS_PINE_SERIES_PIVOT` says that they are there. A lookback limit (`--limit-ta-lookback`) counts both together and stops a run that goes beyond it.
- Changed: in C++, `is_na()` also takes a `std::string` that holds only the byte 0xff for missing; 1.16.0 did so only for an empty one.
- Changed for native hosts: a trail whose distance is too small to move its stop away from its best price, such as 1e-20, trades like one with a distance of zero, whether it is sent so or changed to it; 1.16.0 refused the change, or ended the run when the trail started.
- Fixed for native hosts with a price grid: a limit that is a tick but for its last digit, or but for less than a billionth of a tick, trades at that tick, for example a sell limit at 100.23 on a tick of 0.03; in 1.16.0 it never traded.
- Fixed for native hosts with `QuantizeFillsAndTriggers` and `Directional`: a stop-limit whose limit lies within one tick of its stop fills where its stop is met, at the same price; 1.16.0 filled it a moment later.
- Fixed for native hosts with `QuantizeFillsAndTriggers`: a trail whose start lies between two ticks counts its best price from the tick at which the start is met; 1.16.0 counted from the start as written and could sell at once while the price was still rising.
- Fixed for native hosts with `QuantizeFillsAndTriggers`: a trail with a distance of zero trades at its best price also where another order on the next tick has traded just before it; 1.16.0 gave it that order's price. With a tick of 0.25, a best price of 91.75 and a stop at 91.5 that was sent before the trail, it sells at 91.75; 1.16.0 sold at 91.5.
- Fixed for native hosts with `QuantizeFillsAndTriggers` and `HalfUp`: behind an order that trades short of the price from which its level counts, the bar's way goes on from the price at which it traded. With a tick of 0.25 a buy stop at 100.10 has its turn at 100.125 and trades at 100.10. A sell limit at 100.25 that the program sends when it hears of that fill, or that waits for it with `AfterArmPrint`, then trades at 100.25; 1.16.0 let it wait for the bar's next corner and gave it that price. An order that has waited on the same tick since before trades there, too, behind the first one: two buy limits at 96.375 on the way down to 94.75 both trade at 96.25; 1.16.0 traded the second at 94.75.
- Fixed for native hosts with `QuantizeFillsAndTriggers` and `Directional`: where a price counts more than about sixteen million ticks, a level is met where the price counts as its tick; 1.16.0 met it one tick early, for example a buy limit at 0.23955505 on a low of 0.23955506 with a tick of 0.00000001.
- Fixed for native hosts: a declared series is handed out with the input whose end reaches its own end, also when that is its only one; 1.16.0 waited for the next bar. The interval told with a bar is that bar's own, also on a day that opens late. A program that gathers bars with `TimeframeAggregator`, with a width that is no whole number of them, gets the very first one whole; 1.16.0 gave it its first part alone. That the new bar has ended on the same input is told also where the day ends early.
- Changed for native hosts: on a market of the type `forex`, `cfd` or `crypto` without a list of trading days, a bar of two days (`2D`) of a declared series whose second day has no bar comes with the first bar of the next two days, as a single day does there; 1.16.0 gave it with the last bar that it held.
- Fixed for native hosts: `on_native_timeframe_bar` is called when the bar is handed out, also with lookahead, and the series read inside it already holds that bar; 1.16.0 called it for every hour before the first bar.
- Changed for native hosts: where a comma joins the hours, the last short bar of a day ends where trading ends (16:00 with `0930-1130,1300-1600` in bars of an hour), what trades at its close carries that time, and it is calculated with its own last input; 1.16.0 said 16:30 and calculated it with the next day's first input. A last bar that stands exactly on the close of trading gets its calculation at the end of the run.
- Changed for native hosts: a chart bar that a close, a break or a missing input cuts short is calculated before `on_native_input` (C: `on_input`) tells of the next input. What it calculates sees nothing of that input, and an order that the program sends there no longer trades in the bar before. 1.16.0 called `on_native_input` first in a run over all bars, so what the program had collected there, and the history of the inputs, already held the next day's first input.
- Fixed for native hosts: on a chart longer than its input, an order sent in the notice of a fill at a bar's opening has the time of that opening in its birth (`decision_time_lower_bound`) also where a close, a break or a missing input cuts the bar short. 1.16.0 gave it the end of the bar's last input there.
- Fixed for native hosts: with the hours `24x7` or none, followed by days (`24x7:23456`, `:23456`), a declared series counts from midnight; 1.16.0 took the days for a time and counted from 00:24 or 23:45.
- Added for native hosts: with `NativeRunSpec::series_wait_for_close` (in C the bit `PF_NATIVE_SPEC_OPTIONAL_SERIES_WAIT_FOR_CLOSE` of `optional_mask`) a bar of a declared series waits for the next session's first bar where the day's bars stop before its close, whatever the type of the instrument. Without it the type decides, as in 1.16.0: `forex`, `cfd` and `crypto` wait, and with every other type, or none, the bar comes with the day's last one. With `series_on_chart_grid` the chart's bar that reaches the close ends a bar that waits, as in a compiled strategy, though the last inputs of that chart bar are missing.
- Added for native hosts: `native_calendar::as_written`, the last argument of `TimeframeAggregator`, `parse_session` and `preflight_native_inputs`, reads hours in which every comma starts a new grid, as in a script's session text. Without it a comma joins the parts of a day on one grid, as in 1.16.0.
- Fixed: in a native live run a print outside the trading hours is a bar of its own, as in a run on bars, and the days behind it go on; in 1.16.0 no later print entered a bar.
- Fixed for native hosts: a declared series is put together by the calendar also where the run's own bars are longer than half of its bars, such as weeks from bars of five days, or days from bars of 900 or 1080 minutes: each bar belongs to the week or the day in which it opens. 1.16.0 handed out each of these bars as a week or a day of its own.
- Fixed for native hosts: where the hours name days of the weekend, a declared series of a week or a month ends with the last day they name, in a run on bars and in a stream; 1.16.0 ended it on Friday, and a stream lost the inputs of the weekend. Where the trading day begins with its night part and the hours name days, every week and month closes once. With the day part first and a night past midnight behind it (`0845-1345,1500-0500:23456`) the run's own weeks go from Monday to Friday's night; 1.16.0 counted Friday's day to the next week there.
- Fixed for native hosts: outside the trading hours a declared series within the day is handed out with its last input, and so is an hour that a program gathers by hand; 1.16.0 handed both out with their first, and the other inputs were in none.
- Fixed for native hosts: the bars of a period that a program installs between two runs (`set_native_security_feed`) stay installed; 1.16.0 could throw them away.
- Changed: a native live run may bring an exchange rate curve of its own after `strategy_set_account_currency_fx_series` has cleared the old one; 1.16.0 refused it.
- Fixed: `current_partial_bar()` of a native host with `BatchStructuralBars` has a NaN volume from the first finer bar without a volume on, like the finished bar. 1.16.0 left that bar out of the sum.
- Fixed: when a refused setter ends the run or the stream of a native host, `strategy_last_run_status` is 1; 1.16.0 left it at 0, as after a good run. And a setter without a return value, such as `strategy_set_path_order`, that is refused while a run or a stream is open says why: `strategy_get_last_error` and its code and arguments give the reason. 1.16.0 dropped the value without a word.
- Fixed: with `BatchStructuralBars` a native program can declare a finer feed (`auxiliary_feed`) whose bars have no volume (NaN), as its chart can. In every run a series' own bars (`authoritative_bars`) may have none, also for a period that the input does not divide evenly. 1.16.0 refused both.
- Fixed: when memory runs out while a run takes a bar, a trade or the clock, the native state names `Allocation` as the failure, like the run's own `out_of_memory`. 1.16.0 named `Unexpected` there.
- Fixed: the example strategies and the `pineforge-selected-admit` helper link on macOS 26. In 1.16.0 the linker stopped there over optional strategy functions that they do not define, so a plain CMake build failed (#1727).

### Names and defaults in the C and C++ headers

Rebuild first. Then look for these names; the compiler does not find the ones marked "same name".

- `NativeMarginModel` no longer has `sizing`, `check`, `basis`, `level_base` and `liquidation_min_units`. The types `NativeLiquidationSizing`, `NativeLiquidationCheck`, `NativeMarginEquityBasis` and `NativeLiquidationLevelBase` go with them. `shortfall_multiple` is now `margin_call_multiple` and always counts; in 1.16.0 it counted only with `sizing` set to `ShortfallMultiple`. The C field `margin_shortfall_multiple` is now `margin_call_multiple` too, and its number is `PF_NATIVE_SPEC_FIELD_MARGIN_CALL_MULTIPLE`.
- 2.0.0, breaking for native hosts: what to write for the margin settings of 1.16.0. The C names stand in brackets.

  | In 1.16.0 | Now |
  |---|---|
  | `sizing = NativeLiquidationSizing::RestoreMinimum` (`PF_NATIVE_LIQUIDATION_SIZING_RESTORE_MINIMUM`) | `margin_call_multiple = 1.0`; C++ starts with it, C has no default |
  | `sizing = NativeLiquidationSizing::ShortfallMultiple` (`PF_NATIVE_LIQUIDATION_SIZING_SHORTFALL_MULTIPLE`) with `shortfall_multiple` (`margin_shortfall_multiple`) | the same number in `margin_call_multiple` |
  | `sizing = NativeLiquidationSizing::Flatten` (`PF_NATIVE_LIQUIDATION_SIZING_FLATTEN`) | a large multiple, such as `margin_call_multiple = 1.0e9`; a call never sells more than is held |
  | `liquidation_min_units` (`margin_has_min_units`, `margin_min_units`) | nothing; the units of a call are cut down to whole steps, and where none is left there is no call |
  | `check = NativeLiquidationCheck::PathAdverseExtreme` (`PF_NATIVE_LIQUIDATION_PATH_ADVERSE_EXTREME`) | nothing; to be sold at the calculated level, send a stop of your own at `native_liquidation_price()` |
  | `check = NativeLiquidationCheck::PathAdverseExtremeMark` (`PF_NATIVE_LIQUIDATION_PATH_ADVERSE_EXTREME_MARK`) | nothing; every call trades at the price that shows the shortfall now, and a long with a maintenance of 1 gets none |
  | `check = NativeLiquidationCheck::CalculationOnly` (`PF_NATIVE_LIQUIDATION_CALCULATION_ONLY`) | leave the maintenance fraction out, compare `native_marked_equity(mark)` with your own requirement in the calculation and send a close |
  | `basis` and `NativeMarginEquityBasis` (`margin_equity_basis`, `PF_NATIVE_MARGIN_EQUITY_MARKED`, `PF_NATIVE_MARGIN_EQUITY_BEFORE_OPEN_COMMISSION`) | nothing; the marked equity counts, the fees of open entries taken off |
  | `level_base` and `NativeLiquidationLevelBase` (`margin_level_base`, `PF_NATIVE_MARGIN_LEVEL_MARKED_EQUITY`, `PF_NATIVE_MARGIN_LEVEL_REALIZED_ONLY`) | nothing; the level comes from the same marked equity |
  | `margin_check_allowed`, `resolve_margin_requirement`, `resolve_margin_call_units` and `NativeMarginCheckKind` (`on_margin_check`, `on_margin_requirement`, `on_margin_call_units`, `PF_NATIVE_MARGIN_CHECK_...`) | nothing; the call itself goes through `resolve_execution_terms` and `validate_execution_precommit` like every order |
  | `NativeRunSpecField::MarginShortfallMultiple` (`PF_NATIVE_SPEC_FIELD_MARGIN_SHORTFALL_MULTIPLE`) | `NativeRunSpecField::MarginCallMultiple` (`PF_NATIVE_SPEC_FIELD_MARGIN_CALL_MULTIPLE`) |
  | no margin calls at all | leave the maintenance fraction out and keep the opening fraction |

- `WorkingRequestCore::prepare_margin_call` is removed; `apply_margin_call` records the event at once.
- `WorkingRequestCore::check_execution` is removed. `apply_execution` books a fill that has traded, and it judges neither the fill's size nor the order's age again.
- `EligibilityFacts`, `WorkingRequestCore::eligibility_facts` and `evaluation_eligible` are removed, and nothing takes their place: the order machine alone says whether an order is old enough for a price. The side that `EligibilityFacts` named comes from `known_side` or from the position.
- `LiveRequest::allowance` and the answers `NoChangeReason::StillWaiting` and `AlreadyApplied` are removed, and nothing takes their place: no order keeps an allowance between two prices.
- `sampled_max_runup` and `sampled_max_drawdown` of `Trade` and `PyramidEntry` are now `sampled_max_runup_pct` and `sampled_max_drawdown_pct` and hold percentages; 1.16.0 kept money in them.
- `SymInfo` has `country`, `session_corrections` and `session_holidays` before `mintick`. Initialize it by name: an initializer by position that goes as far as `mintick` no longer compiles. `strategy_set_symbol_facts` takes these three facts as well.
- `BacktestEngine::syminfo_mintick_` is gone; read `syminfo_.mintick`. In a class built on `PineStrategyHost` the name still works.
- A converted strategy in C++ needs a price step: with `SymInfo::mintick` at 0 its run ends with an error that names `Market::tick`. 1.16.0 ran it and rounded no price. `strategy_set_syminfo_mintick` refuses 0, as before.
- `native_calendar::TimeframePairing::StreamMonthlyInputRefused` is gone: a live run takes bars of one or more months as its input.
- `strategy_trail_best_price` and `BacktestEngine::trail_best_price()` give the best price since the position was opened, its opening fill included: the highest of a long, the lowest of a short. They need no trail, and give `NaN` while nothing is held (same name). 1.16.0 gave the price of the last opening fill and never moved it. The protected member `trail_best_price_` is gone; call the function.
- `SessionCalendar::day_mask()` gives every weekday when the schedule names none, where 1.16.0 gave 0; `declared_days()` gives the days as written (same name).
- `WindowCacheCapacity::pages` and `CacheDefaults::ta_history_pages` now have a limit by default. Set `kKeepResident` to keep everything in memory (same name).
- `TimeframeAggregator::feed` also takes the time of the next input and the close of the calling bar as `std::optional<int64_t>`, and `next_fixed_completion` the time of the next input; an optional can hold the instant 0. Plain numbers read as in 1.16.0: zero means that the time isn't known.
- `TimeframeAggregator::set_native_periods`: the exchange's last bar ends with the period that holds its trade instant; 1.16.0 went by its opening alone. If the chart goes on behind these bars, give an instant inside the last of them, not the chart's last row. For a week or a month made of daily bars `bar_label_ms` gives the opening of its first day; 1.16.0 gave that of the day asked for.
- `EvaluationContext` holds the price's place and the driver's class alone: `cohort_side`, `existing_matching_bit` and `pre_open_birth_eligible` are gone from it, and nothing takes their place. `WorkingRequestCore::apply_trigger` takes no driver class any more, and `std::optional<bool> buys` where it took the position's side: whether a close on a roster buys. A call that passes a `Side` doesn't compile any more. `working_is_buy(live, side)` is now the static `known_side(live)`: `Side::Long` for a buy, and empty as long as the request doesn't say, as for a close on a roster.
- `WorkingRequestCore::issued_incarnations()` returns a view by value. `AuxFinerFeed::bars()` can allocate and is no longer `noexcept`; `rows()` reads without copying.
- `restore_replay_risk_config` puts back every risk limit of a script's run, also the sides that may open, at any point of the run. A restore during a run ends with it. It can allocate and is no longer `noexcept`.
- `PineSecurityChartPublisher` still compiles, but nothing calls its `publish_security_chart` any more: `evaluate_security` gets the final value of a request with `lookahead` on. `register_security_chart_eval` and the last argument of `register_security_eval` no longer change how a request is read (same names).
- `kRunFailureCodeCount` is 91 (1.16.0: 90).
- `pineforge/checked_settings.hpp` and `pineforge/log.hpp` no longer bring `<iostream>`, `<sstream>`, `<iomanip>` and `<locale>`. A C++ file of your own that needs one of these has to include it itself, as the converter's files do.
- The run settings live in the inline namespace `native_run_spec_v4` (1.16.0: `native_run_spec_v3`). Leave the inner names out of your code and write `pineforge::NativeRunSpec` and `pineforge::native_order::Request`; they change with a version.
- `ta::ExtremeWindow` and the class `ta::ExtremeRing` are gone, and with them the second constructor argument of `ta::Highest`, `ta::Lowest`, `ta::HighestBars`, `ta::LowestBars`, `ta::Range`, `ta::Stoch` and `ta::WPR`. Leave that argument out: every object now has the window that `CallWindow` chose.
- Removed without a replacement: `BacktestEngine::runtime_context_early_close_completes`, `BacktestEngine::settle_execution_selected_with_lifecycle`, `PineStrategyHost::sort_same_bar_exit_trades`, `PineStrategyHost::adapter_core_sizes_default_opening`, `PineStrategyHost::market_admission_journal`, `PineStrategyHost::enable_pine_intraday_cap` with `PINEFORGE_HAS_EXPLICIT_PINE_CAP_V1`, `PriceTickTable::on_finest_grid`, `SymInfo::tick_scale`, `aggregate_bucket_open_ms`, `aggregate_grid_close_ms`, `session_day_stamp_open_ms`, `SessionClockSwitches` with `session_clock_switches`, `PineMapKeyEqual`, `PineMapKeyHash`, `MapPairLimitScope`, `detail::drawing_object_name`, `WorkingRequestCore::refresh_point_allowances`, `SeriesWindowExtreme::kMaxBarsBack` (it was 15000), `report::EquityPointSourceV1`, `report::HeldEquityPointV1`, `report::EquityVisitorV1`, the two overloads of `metrics::compute_equity_stats` that take such a source (no version defined them), `IExecutionConsumer::is_native`, `INativeDriverSink`, the protected members `net_profit_roundoff_bound_`, `net_profit_roundoff_value_` and `trade_percent_prefix_` of `BacktestEngine` and `chart_ema_na_warmup_`, `foreign_security_series_` and `historical_security_lookahead_projection_` of `PineStrategyHost`, the headers `pineforge/source/market_admission.hpp`, `pineforge/source/pine_security_timeframe.hpp` (its one function was `same_calendar_timeframe`), `pineforge/compat/pine/market_admission.hpp`, `pineforge/compat/pine/exit_lifecycle.hpp`, `pineforge/compat/pine/exit_activation.hpp`, `pineforge/compat/pine/order_birth.hpp`, `pineforge/compat/pine/order_priority.hpp` and `pineforge/compat/pine/reservation_expansion.hpp`, the order types in `intraday_cap.hpp` of the same folder, and the test hooks `FixtureCloseCallsite`, `fixture_close_callsites`, `fixture_close_pending_debt` and `fixture_close_admitted_total` of `PineExecutionAdapter`. `TradeLedger::sampled_max_runup_at` and `sampled_max_drawdown_at` are removed too; read these figures from the trade row. `count_selected_executed_primary` is removed; read `fed_script_bars` of `plan_selected_primary`, or ask `count_selected_retained_primary`.
- Also removed without a replacement: the headers `pineforge/broker_events.hpp` and `pineforge/position_close_obligation.hpp` with every type in `pineforge::broker`, and these protected members of `BacktestEngine`, which nothing filled in 1.16.0 either: `opening_obligations_`, `position_close_obligation_`, `fold_exit_trail_peak_`, `account_currency_fx_broker_epoch_initialized_`, `account_currency_fx_broker_epoch_`, `is_tail_bar_`, `magnifier_samples_`, `magnifier_dist_`, `script_tf_agg_`, and the stream cursors from `stream_input_tf_ms_` to `stream_input_mode_` with the type `StreamInputMode`. The protected member `position_close_obligation_` of `PineStrategyHost` is gone too; it told whether the close of the daily filled order limit was still due.
- Removed, because the order machine keeps these facts itself: the classes for an order's origin, its cancellation, its reservations and the life of its exit legs. Gone are the headers `pineforge/exit_leg_lifecycle.hpp` with the namespace `pineforge::exit_legs`, `pineforge/leg_activation.hpp`, `pineforge/order_cancellation.hpp`, `pineforge/reservation_expansion.hpp`, `pineforge/detail/adapter_exposure_storage.hpp` and `pineforge/detail/disk_resident_id_table.hpp`, the types `OrderBirth`, `BirthCursor`, `BirthCursorDomain` and `BirthCursorPosition` in `order_birth.hpp`, `QuantityRequest` and `QuantityReservation` in `quantity_intent.hpp`, `ExitLegLifecycle` in `engine.hpp`, `native_order::ObserveTrailExtremum` and the protected class `PineStrategyHost::SourceCloseObligationView`. A program reads its waiting orders with `native_working_requests()` and a trail's best price with `trail_state()` (C: `strategy_native_working_get_v1`, `strategy_native_trail_state_v1`), and those of a script with `strategy_pending_order_get`. It gives an order's size as a `QuantityIntent`.
- `BacktestEngine` is another name of `pineforge::NativeStrategyHost` now, and there is no class below the native host any more. What derives from the native or the script host, holds a pointer to either name or calls `BacktestEngine::free_report` needs no change for this, converted scripts included. Three things need a hand: a line `class BacktestEngine;` in your own file (include `pineforge/engine.hpp` instead), `friend class BacktestEngine;` (name `NativeStrategyHost`), and a class made straight from `BacktestEngine` with an `on_bar` of its own (derive it from `NativeStrategyHost` and calculate in `on_native_bar`; 1.16.0 refused every run of such a class, because nothing could configure it). The position, the account, the settings, the trades, the report and the other parts of a host are classes of their own in `pineforge/engine.hpp`. A C handle points at the first of them, `pineforge::StrategyHandle`, at the same address as before.
- Gone from the native host, with the script host as their new place: `last_bar_time_`, `last_bar_index_`, `barstate_islast_`, `prepare_script_run`, `snapshot_script_state`, `restore_script_state` and `commit_script_state`.
- The protected member `BacktestEngine::slippage_` is removed; nothing read it in 1.16.0 either. Set `NativeRunSpec::slippage_ticks`, or `PineStrategyConfig::slippage` for a script.
- The protected member `BacktestEngine::host_mutation_guard_inert_` is removed. A C++ host that wants something else than the error when a setting comes during a run overrides `guard_native_mutation`.
- The protected member `BacktestEngine::account_fx_identity_` is removed. A C++ host gives a run its rate in `NativeRunSpec::account_fx`.
- 2.0.0, breaking for C++ hosts: the protected list of the open lots, `pyramid_entries_`, is no longer a `std::vector<PyramidEntry>`, though it reads and writes like one. Take it as `const auto&`. Where a function needs such a vector, copy the lots: `std::vector<PyramidEntry> lots(pyramid_entries_.begin(), pyramid_entries_.end());`.
- `order_action::plan` and its answer, the class `order_action::Plan`, are removed. A program asks `inspect_native_settlement` what an order would close and open.
- 2.0.0, breaking for C++ hosts: eight protected fields of `BacktestEngine` can be read as before but not set, because a run works them out when they are read: `max_equity_`, `min_equity_`, `max_drawdown_`, `max_runup_`, `win_trades_count_`, `loss_trades_count_`, `eventrades_count_` and the curve `equity_curve_`. Reading stays as it was (`double drop = max_drawdown_;`); where a template has to guess the type, write `double(max_drawdown_)`. A program that keeps a curve of its own adds a point with `store_equity_point` and changes one with `last_equity_point` or `replace_equity_point`. A reference to an open lot shows its `max_runup` and `max_drawdown` as they stood when it was taken, so take it anew for each question.
- `IntradayCap` in `pineforge::compat::pine` only names the day by which a script's limit of filled orders counts, since the order machine counts the fills. Everything else of it is removed: its functions that counted fills, admitted orders or decided the close, `budget()`, `due_cause()`, `next_action()`, `reset_run()` and `risk_day()`, the types `Admission`, `AttemptOrigin`, `Calculation`, `CapClock`, `CloseCause`, `CloseDecision`, `CloseNextOpen`, `CloseNow`, `CloseQuotaTransfer`, `ContinuationCandidate`, `DirectCloseRouting`, `Dispatch`, `FillOutcome`, `IntradayOrderBudget`, `MatchedAttempt`, `OrderKind`, `OrderRiskDay`, `Placement`, `Prices`, `QuotaAdmission`, `QuotaTrigger` and `Side` of that namespace, the header `pineforge/compat/pine/intraday_order_budget.hpp` and the test hook `PineStrategyHost::fixture_cap_due_pending`. `session_day_key` takes a `DayCursor*` where it took the flag for session legs.
- 2.0.0, breaking for C++ code built on the script layer: a script's limit of filled orders in a day stands beside its five other limits, in `PineReplayRiskConfig::max_intraday_filled_orders`. Gone are `cap_attachment`, `cap_configuration` and `cap_declared` of that struct, the types `CapAttachment` and `CapConfiguration`, the argument of the first type in the constructors of `PineStrategyHost` and `PineExecutionAdapter`, and `cap`, `priority`, `enable_intraday_cap` and `attach_execution_adapter` of `PineExecutionAdapter`. `attach_pine_execution_adapter()` of `PineStrategyHost` can still be called and does nothing: every script's run has its limits and the order of its fills without it.
- The constants `kMarginCallLabel` and `kFillCapCommentPrefix` in `pineforge::source` are removed. Nothing reads them any more.
- Also removed without a replacement: `display_waypoint`, `has_market_defaults`, `CoreFailure::StaleHandle` and `CommittedExecutionFacts::committed_action` in `pineforge::native_order`; `native_failure_cause`, `native_failure_recipient` and `native_failure_cursor`; `internal::DualEntryStopPathWinner`; `hhmm_to_minutes`; `next_source_bar`, `broker_bar` and `confirmed_input_bar_at` of `source::PineScheduler`; `max_drawdown_is_percent` and `max_intraday_loss_is_percent` of `PineExecutionAdapter`; `market_admission_fields`, `short_seed_collision_role_v1` and `FixtureIntentRow::frozen_market_own_units` of `PineStrategyHost`; and `kSlots`, `kPairCacheBytes` and `kAdapterCacheBytes` of `detail::IdTableReadCache`.
- 2.0.0, for C++ hosts: `native_order::LimitPenetrationPolicy` and `stage_limit_penetration_policy` are gone. Set two words of `NativeRunSpec::order_rules` instead: `limit_distance_at_opening` for `require_at_open`, and `limit_distance_behind_stop` for `for_activated_stop`. The second one holds for every stop-limit of the run. In C they are the bits `PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_AT_OPENING` and `PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_BEHIND_STOP` of `order_rules`. The distance itself is still `limit_fill_penetration_ticks`.
- 2.0.0: a script's run keeps no work files of its own any more for sorting trades and for exits, so `pf_report_cache_stats` and the peak use of a run's memory area can be smaller. Gone with them are the header `pineforge/source/exit_scratch.hpp`, `set_trade_scratch` and `trade_scratch_order` of `PineStrategyHost`, `PineExecutionAdapter::bind_exit_scratch` and the macro `PINEFORGE_HAS_TRADE_SCRATCH_V1`.
- Also removed, because only the state hash or a test read them: `exit_phase_prefix`, `resident_exit_phases`, `fold_exit_phase`, `position_tail_work`, `pending_scan_work`, `anchored_relative_stats`, `source_entry_slot_count`, `fixture_mutable_cancellation`, `fixture_coof_cursor_is_bar_close` and `fixture_pending_snapshots` of `PineExecutionAdapter`, the last one replaced by `visit_fixture_pending`; the test hooks `fixture_cap_calculation`, `fixture_cap_clock`, `fixture_intraday_cap_latched` and `fixture_chart_day_key` of `PineStrategyHost`; `WorkingRequestCore::managed_history_owner`; `TradeLedger::exit_id_suffix_matches`; `held_observation` and `held_exposed` of `EquityMetricsFold`; `OpenReportRowSource::set_pnl`; and `detail::journal_codec::WorkOperation`.
- Also gone are some protected names that a class built on these hosts could use: `tick_band_reference_price`, `stage_tick_band`, `hold_script_average_price`, `release_script_average_price` and the field `source_configuration_` of `PineStrategyHost`, and `fold_equity_extreme`, `fold_report_equity_extreme`, `fold_trade_percent_prefix`, `refold_summary_equity_tail`, `reset_trade_percent_prefix` and `validate_close_trade_counters` of `BacktestEngine`: a run works out its highest and lowest equity and the percentages of its trades when they are read.
- Replaced: for `ExecutionAppliedEvent::interval_last_traded_close_ms()` read `cursor.point.last_traded_close_ms`; for `write_o` and `write_k` of `report_sink::LineWriter` call `write_o_from` and `write_k_from`, which take a function that gives each value; for `source::tv_money_round` call `order_action::money_round`.
- Changed for C++ hosts: `source::pine_enum_str_at` stops the run with `pine_array_error` (`index_out_of_bounds`) at an index outside its table; 1.16.0 gave the last entry, and an empty text for an empty table.
- `source::PineScheduler`, the clock of the script layer, also loses the public functions `applied`, `clear_script_position_view`, `confirmed_input_count`, `confirmed_script_interval_complete`, `coof_recalculation_due`, `freeze_script_position_view`, `next_input_waypoint` with the type `InputWaypoint`, `recalculate`, `retain_confirmed_input`, `script_position_view`, `source_bar_count`, `source_bar_index_for` and `sub_bar_complete`. Nothing takes their place.
- Removed: the header `<pineforge/native_calc_point.hpp>`. It named the points of a schedule that no program could ask for. Take the include out; nothing takes its place.
- Removed: `runtime_subdivision` and `runtime_subdivide` (use `runtime_children`), `ta::nearest_rank_of`, and `ta::PercentileWindow::push` and `repush` (use `push_paged` and `repush_paged`).
- Removed without a replacement: `native_module::copy_bar` and the virtual function `BacktestEngine::finalize_bar`, which nothing called in 1.16.0 either.
- Removed without a replacement: the headers `pineforge/detail/id_pair_ordered_fold.hpp` and `pineforge/detail/id_pair_slab_fold.hpp`, the second parameter of `detail::IdPairStore`, and the functions that put an id table into the block of bounded memory (`detail::IdPairStore::bind_scratch_tables`, `detail::DiskIdTable::bind_scratch`, `require_insert` and `require_inserts`). Only the old script layer used them.
- Changed: no run gives `engine_invariant` with `reason=order_key_hash_collision` any more, because the names of orders are compared whole. The value stays in the catalog.

### Known issues

#### Scripts

- With `currency =` a requested week's or month's open, high and low, and all four prices of another symbol's, are converted at the rate of the bar's opening. Nobody has compared these with Pine yet.
- Inside `request.security()`, `request.currency_rate()` gives the rate at the opening of the requested bar, as in 1.16.0. On bars of four hours or more Pine gives the rate that is in force at the end of the whole run, on every bar. That looks into the future, so this stays as it is. A requested bar that opens before the pair's first rate is `na`, with a warning: let the rates begin ahead of the first requested bar. Nobody has compared `strategy.convert_to_account()` and `strategy.convert_to_symbol()` inside a request with Pine yet.
- In two rare cases a trade shows the comment of the exit's other stop. Its price, time and size are right.
- On a chart of days of a contract that has expired, Pine never confirms the last bar. Here `barstate.isconfirmed` is true on every historical bar, so a script that orders only on confirmed bars can place one more order on that last day.
- At prices below zero a trailing stop whose start or distance isn't a whole number of ticks can trade a few ticks away from its place. At prices above zero it is right.
- A script that opens more than its own `strategy.risk.max_position_size` with `strategy.order()` and then calls `strategy.entry()` on the same side can hold a negative size. Beside it, with `close_entries_rule = "ANY"`, a margin call that comes with the very fill that reaches a daily limit is forgotten; in Pine it is kept and sells later, if a trade is still open then.
- The released image shows none of the converter's warnings, neither on the screen nor in the report, also with `PINEFORGE_TRANSPILE_ONLY=1`: for example that `syminfo.root` is `na` unless the symbol's file names it, or that a request of the bare ticker reads the chart's own bars. The converter inside the image prints them; the line for it stands in pineforge-4pass/pineforge-codegen-oss#867.

#### C++ programs

- Send a program's orders before the script's calculation, or after it as market orders for the next opening. Between the two, before the script's own orders have had their turn, a program's order can leave the script's orders wrong, in a few rare combinations of calls.
- At a price of exactly 0 a program's stop or trail can trade differently beside a script than alone.
- Calls of `strategy_close()` without a number are one and the same close, so `strategy_close("A")` and `strategy_close("B")` in one calculation close only what the second one asks for; 1.16.0 closed both, unless orders fill on the close. Give every `strategy_close()` a number of its own as its last argument, counted from 1; under `close_entries_rule = "ANY"` read the next point first. Two closes of one entry in one calculation aren't kept apart by numbers there either: send one close for all that is wanted.
- Under `close_entries_rule = "ANY"` such a number closes a part of an entry once, as one written `strategy.close` does, and calls without a number all count as one: of 100 units a call for 30 percent closes 30, and a second call two bars later closes nothing; 1.16.0 closed 21 more. No warning comes. To close an entry in steps, give each step, on its own bar, a number of its own (1, 2, 3), and begin at 1 again with the next entry. An entry of the same name that comes in while the first is still open loses the same parts as it opens: give it another name.
- `strategy_close("A")` and `strategy_close_all()` in one calculation leave the trades of other entries open under `close_entries_rule = "FIFO"`, as they do in Pine; 1.16.0 closed everything. Call `strategy_close_all()` alone.
- A program of your own that sets a memory limit and hands over its whole list of trading days with `set_symbol_calendar` (C++), or runs a strategy a second time without naming the days again: if the price bars begin before the list does, a request shows the week or month in which the list begins as if it were already over; beside the exchange's own weeks or months it can show a price that is still to come. The run says nothing. `pineforge-run`, `pineforge-live`, `pineforge-hpo` and the Python runners don't meet it. Name the days one by one before every run, with `set_syminfo_metadata` (C++) or `strategy_set_syminfo_metadata` (C), or begin the list a year before the first bar, with every trading day in it and no day off.

A script without such a program is not affected.

#### Days, weeks and trading hours

The warnings of a run stand in its report, under `diagnostics.warnings`; the screen shows only some of them. `pineforge-live` and a search with `pineforge-hpo` show none: run the script once with `pineforge-run` and the same files first, and read them in that report.

- **A list of all trading days has to begin well before the data.** If your list (`symbol_calendar_days`) begins with the first price bar, behind it or only a little ahead of it, the first week, month or quarter of the data can come out wrong: empty, as if it were already whole, or, beside the exchange's own daily, weekly or monthly bars as a second file and only there, with its own close weeks too early, also with ordinary files and on a real one. On a chart of months a request for `3M` can show March's close in January and February, and on a chart of weeks one for `M` the month's close in its first weeks, also without `lookahead`. The run mostly warns (`listed_days_begin_late`), but not if the list begins inside the first bar of a weekly or monthly file. 1.16.0 showed other such prices, too. Begin the list a year before the first bar, with every trading day in it and no day off (1 January is a day off in most markets, but a trading day for coins; a day off on the list makes a month that begins behind it look cut off): then no file with whole trading days showed a price too early.
- **A day missing in the list of all trading days.** If the market traded on a day that your list (`symbol_calendar_days`) leaves out, the run takes it for a day off. Beside the exchange's own daily, weekly or monthly bars a request for `W` or `M` can then show the close of that week or month one trading day too early, also without `lookahead` and with ordinary files (61 of 4,812 scripts that we made for it). `2D` and `3D` hold other days from there on (1,990 of 2,063 scripts), and on the exchange's daily file the bar of that day counts for the next day on the list. No warning comes. Put the day on the list: without the hole none was early.
- Seven rare kinds of days and price files are read one bar late or in the bar beside it. Two of them came early in six of the 6,370 scripts that we made for them, each beside a day off that nobody had told. Stamp each day at its opening and name the days off in `session_holidays`: that avoids most of them.
- A file of a New York share's regular hours that holds bars beside them on one date, such as a print at 16:05 or a day that opens at 7:00, is taken for a chart with early and late trading from that date on. `session.islastbar` is then true only on a bar that reaches 20:00, so a strategy that closes everything on the day's last bar keeps its position. 1.16.0 had it right. The run says that bars lie outside the hours (`bars_outside_named_hours`), not that the flag is off. Take these bars out of the file, name that date's own hours in `session_corrections` and all your days off in `session_holidays` with it, or read `session.islastbar_regular`, which stays right.
- On a chart of two days or longer, a file of the symbol's own days that is cut at midnight UTC inside the trading hours, such as `1700-1700`, shows a price too early: a request for days gives the first two or three hours of the next chart bar on most bars, also without `lookahead`. If the file has a row of its own for Sunday's trade, nearly every bar does so, and a bar that ends on a Friday gives that row, about 50 hours early. A chart of weeks can show it, too, with some files that have such a row. On hours with a night apart from the day, such as `0845-1345,1500-0500`, it is the whole night behind the bar. No warning comes, because ordinary files carry midnight UTC as well. 1.16.0 did the same, and refused such a run on a chart of months. Hand in days that begin where the hours open.
- The exchange's own weeks or months can be made of whole sessions and carry the stamp of a day cut elsewhere, the one that holds their first trade. A request without `lookahead` then shows their close one chart bar early, up to 17 hours behind the end of that bar. The run warns (`days_cut_elsewhere`). 1.16.0 showed it early more often and said nothing; in a few files that we made it was right. Hand in weeks and months stamped at their openings.
- If the exchange's own months are each stamped at the close of their first day, and the days beside them are cut at another place's midnight, a request for `M` can show a month's close weeks too early (59 days at most), mostly without a warning. We have met it in made files alone, on hours without a break such as `1700-1700`, where a month on file begins on a Friday. 1.16.0 was seldom early there, and seldom right. Hand in days that begin where the hours open.
- If a script keeps a timeframe in a variable and writes it again between two requests, it makes these requests while it runs. If its daily file is then cut at another place's midnight, and the exchange's own weeks or months are on file beside it, such a request for `close[1]` with `lookahead` shows the close of the data's first week up to four days too early, and that of the first month up to 18 days. On a market round the clock whose weeks are stamped at the close in front, a chart of weeks shows nearly every week up to four days too early; 1.16.0 was right there. No warning comes. Write the timeframe as a fixed text, or hand in days that begin where the hours open.
- Such a script can also show a price too early on a chart of two weeks that is made of the chart's own weeks, if these are cut at midnight UTC and the exchange's days beside them are whole: a request for `D`, also without `lookahead`, gives the first hour of Sunday's evening in place of Friday's close. No warning comes. Write the timeframe as a fixed text, or run a chart whose bars begin where the hours open.
- A daily file that comes from another source than the chart's own bars is read one day late if each of its days is stamped at its own close, such as a share's at 16:00, and its openings and closes aren't the chart's. On a chart of days a request for `D` then shows yesterday's bar, and weeks and months are off by that day, mostly without a warning. The value is an older one, never one from the future. 1.16.0 showed the right day on a chart of days. Stamp each day at its opening.
- Some sellers cut the daily bars of currencies and spot metals at 21:00 UTC all year, on hours such as `1700-1700` an hour ahead of the opening in winter. Beside the exchange's own weeks or months, a request for `M` without `lookahead` then shows December's close until the end of February on a chart within the day, or of days made from it, and the first week of the year can come a week late. The value is an older one, never one from the future. 1.16.0 had these weeks and months right. No warning says so. Hand in days that begin where the market opens, or leave the daily file out: then they are right.
- On a chart of days whose bars are cut at midnight UTC, a requested month (`M`) is `na` for the first month of the data if they begin in the middle of it and the run is told the list of all trading days; 1.16.0 showed its close. The first week can be missing in the same way. Let the data begin with a month's first trading day, or hand in whole trading days stamped at their openings.
- On a chart of weeks a requested month (`M`) is `na` until the first whole month of the data is over; 1.16.0 showed the piece of the month in which the data begin.
- On a chart of two-day bars joined from shorter rows, an array of daily closes puts the rows of an early opening into the day before.
- On a chart of weeks or months whose bars are stamped ahead of their opening, a request for days with `lookahead` shows the day before. The warning `chart_bars_stamped_ahead` names it. Stamp both files the same way.
- A daily file that is cut by the clock has a row for a holiday with a short session, too. If only `session_holidays` names that holiday, the chart of days gives it a bar of its own, as 1.16.0 did; in Pine it belongs to the next trading date for futures. Give that next date its hours in `session_corrections`, with the holiday's in front of them, such as `1700F2-1200F1,1700-1600` behind a Monday off.
- A week or a month opens with its first day that has a bar. In Pine a month opens on a weekday that had no trading if that day isn't known as a holiday, such as a day lost to a storm; nobody has compared a week yet. Only the opening time differs (`time` of a requested week or month, `time("W")`, `time("M")`), not a price.

#### Live runs

- For a market whose trading day begins on the evening before, a live run on bars of days or weeks stops behind several days off in a row if it is told the list of all trading days alone. Name the days off in `session_holidays`, too.
- If the hours have a night apart from the day and name their days, such as `1900-0745,0830-1320:23456`, and the market trades Monday's night on Sunday's evening, a live run on bars of minutes stops at the first bar behind a weekend and names the bar that it misses, as in 1.16.0. Leave the day numbers out: the run goes on with the values of a finished run and still stops where a bar is missing. Write such hours as `1900-0745U0830-1320`, which has the bars of Pine's chart. With the comma a chart of an hour has others, and the run warns that the hours name no days (`session_days_not_named`). `stream_advance_time`, which the message names, helps only where the chart's bars are the ones that you push.
- On two- or three-day bars it stops when the feed sends two rows for one listed trading day. Send one row for the two dates.
- A live run takes a warm-up of up to about four million bars, nearly eight years of one-minute bars without a break, and less for a strategy that keeps more for each bar. With more it ends before the first live bar with `native ledger database operation failed`, as in 1.16.0. Hand in fewer bars.
- Days that are stamped by another place's clock, on the evening before their date, stop a live run when the clocks change there.

#### Memory

With a disk that has room for its work files every backtest ends with the same result under any memory limit that holds the program, its price bars and 12 MiB to work in. A smaller limit is refused at once, and the message names the smallest one that is accepted. That one is for emergencies: a long run can take a hundred times as long there. With the number that the program takes by itself it takes hardly longer than without a limit. In a container without a disk a run with a memory limit stops with a message once that limit is full. Without a limit the system can still end it, when the program and its files together need more than the container has; the image says so before the first bar, with the container's size. Set `--container-memory-limit auto` or `--process-memory-limit`, or mount a disk and name it with `TMPDIR`. One kind of program of your own is an exception (it stands in "C++ programs" above), and six things still have a limit of their own:

- A live run can stop with a message when the script's own lists need more than its limit. Start it again with a larger one: it goes on from its ledger.
- A search with many workers whose script keeps very long lists can need more memory than there is. All workers run in one program, so the system then ends the whole search, and the command says so. Use fewer workers and set `batch_size` to the number that you had before: the best trial is the same. With `--trials-file` the finished trials are kept, and `--warm-start` goes on from them.
- A list of candidates with more than 50,000 rows or 32 MiB is refused. Cut it, for example with `split -l 50000`, and run one study for each part. The better of the best values is that of the whole list.
- A search can't go on from a result or a trials file of more than 256 MiB. Cut the trials file into parts, turn each into the binary form with `pineforge-hpo warm-encode`, and join them. A study with a pruner doesn't take the binary form: there, take fewer rows.
- With a memory limit, bars from a pipe, or a bar file with a line of more than 64 KiB, are refused. Write them into a plain file first.
- In a container of less than 384 MiB the system can end the compiling of a strategy; a line says so before it begins. A very long script can need about 850 MiB. Compile it once in a larger one; the run can then have a much smaller one.

#### Speed

- `time("2D")`, `time_close("2D")` and `time("3D")`, asked on every bar of a chart of days, take longer than in 1.16.0: 0.06 to 0.16 seconds for twenty years, where it was 0.02 at most, and up to 0.3 on hours such as Taiwan's.
- Corrected in 2.1.0: this list said that about one in seven whole runs takes longer than in 1.16.0. That was wrong, for the two versions had been timed on different rented machines. On one machine, with 104 strategies of ours on two price files, from start to end, in three rounds, with and without a long list of trading days, none of 624 comparisons took longer than with 1.16.0, and the slowest took 0.27 of its time.
- A loop that adds up all closed trades on every bar takes longer the more trades there are. 1.16.0 kept such a sum by itself; 2.0.0 reads all trades again. Over a million bars 2.0.0 is still faster with up to about 4,500 closed trades; with 10,000 it takes twice as long as 1.16.0, 21 seconds against 10. Keep the sum and add each trade once, when it is new: then it takes 3 seconds. [The page on fast scripts](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/v2.0.0/docs/faster-scripts.md#1-adding-up-all-closed-trades-on-every-bar) shows both ways.
- Trading days that stand in the symbol's file (`PINEFORGE_SYMINFO`, `--syminfo`) beside `type` and `session` hold up `pineforge-run` more the longer the list is: 7,000 days by about 0.3 seconds. Move them, that is `symbol_calendar_days` and every `symbol_calendar_open:<i>` and `symbol_calendar_close:<i>`, into the file's `syminfo_metadata` object, beside what it holds already: then it is about 0.05 seconds, and the trades are the same. Leave everything else where it is: days off, `qty_step` and texts set nothing in that object.
- With a memory limit a list of more than 3,840 trading days (`symbol_calendar_days`) takes seconds at the start of every run when its days don't come in order. In a container without a disk, as on Cloud Run, a run keeps such a limit by itself below 2 GiB plus twice the size of its price files. A file with sorted names, as `json.dump(..., sort_keys=True)` writes it, with 7,000 days took 14 to 33 seconds. Name the days in order: `symbol_calendar_open:0`, `symbol_calendar_close:0`, `symbol_calendar_open:1` and so on, or first all openings and then all closes, each by its number. Change only the order in the file, no number.

#### What a price file doesn't say

The program can't fix these by itself, because the file doesn't hold the answer.

- **A chart of weeks or months, and a day off at the end of one.** On hours over midnight an exchange counts the evening before a day off, and on some holidays the trading of the day itself, for its next trading date. If nobody tells the run of a day off at the end of a week or a month, a chart of several days, weeks or months beside the exchange's own weekly or monthly file (new in 2.0.0; on a market with days off it needs a column `time_close`) can show the close of the NEXT one on this one bar, when a script asks for `W` or `M` without `lookahead`. On a real market with a night session this happened in seven of 81 weeks made from daily bars, each with its Friday off, and in eight weeks and four months made from 15-minute bars. Where the weeks are made from whole days, the run warns that weekdays without bars weren't named (`weekday_without_bars_counted`), but not that a price can be early; elsewhere it mostly says nothing. Where they come in as a file, a request for `D` can show that later week, too. With `lookahead`, on a chart of days, too, a week that ends with a holiday that trades closes with the holiday's price instead of the price of the day before. Name every day off in `session_holidays`, and make the chart's weeks from daily bars or hand in the exchange's own: with both no week came early without `lookahead` on ten real markets. Made from 15-minute bars, two weeks and a month still did, the last ones in front of a long New Year's break.
- **Another symbol's daily file without closing times,** like most downloaded chart data. Where that symbol's trading hours aren't told either, or its days are stamped at midnight, a day counts as 24 hours long, and a daily chart shows a share's day one day late, as in 1.16.0. The run names such a file. Put the time at which each bar closes into a column `time_close`.
- **Another symbol, and a day off or an early close of your own market.** If the run isn't told of it, a request can show a price from after your market has closed. The run warns of it: on bars of up to four hours, and on days that it joins itself, it names the date (`other_symbol_beside_unlisted_day`); on a file of days or weeks it says that such bars don't show these days (`other_symbol_beside_daily_bars`). It says nothing in these cases: on a file of days or weeks you named some of these days but not all, or both symbols have the same hours and time zone but other days off; with `lookahead`, a week or a month of the other symbol begins with a day off of its market and its daily bars aren't on file; or, on a chart of days or longer bars, you named a day off that did trade: without `lookahead` a requested week or longer can then show one or two days early, and with `lookahead` the run warns (`whole_session_on_day_off`). Name every such day in `session_holidays` or `session_corrections`. A day off that did trade stays on the list if the exchange counts its trading for the next trading date, so that its own daily file, in whole trading days, has no bar for that day; if that file has one, take the day off the list. Days cut at a midnight have a bar for it either way and don't show which. Where a price is still early then, hand in whole trading days stamped at their openings. If you never gave the chart's own trading hours, the run takes its market for open round the clock and says only that (`symbol_facts_by_default`): on a daily chart every bar then shows another symbol some hours early, as in 1.16.0. A live run stops behind a day off that it wasn't told of, as in 1.16.0, because bars could be missing there.
- **Another symbol's first day on file.** The first daily bar shows from the hour at which that market opens on that date. If its data begin later on the date, as with a night session, a request with `lookahead` shows this one bar too early up to then, once in a run. Let that symbol's file begin a day ahead of the chart.
- **Another symbol's bars stamped while its market is shut,** such as at 17:00 beside the hours `1800-1700`, or in the pause between its night and its day. With `lookahead` they can show from the stamp on, ahead of the opening, as in Pine and in 1.16.0. The run mostly warns (`other_symbol_stamped_early`, `other_symbol_stamped_late`). On hours that name the days, such as `1900-0745,0830-1320:23456`, with a month that begins on a Saturday, it can say nothing, or that the bar shows late although it shows early. A finished bar, such as `close[1]`, is right. If your file has the stamps of Pine's own chart, leave them: the value is right, and the warning goes in the next version. Otherwise stamp each bar at its opening.
- **Another symbol's whole days, stamped on the evening before while its market still trades,** such as at London's midnight or at 18:00 beside the hours `0400-2000`. On bars of an hour the close of the day then shows one or two hours early, on one or two bars a day, also without `lookahead`; with `lookahead` and the stamp at 18:00 the day shows up to nine hours early. The run says nothing, or that the bar shows late (`other_symbol_stamped_late`). 1.16.0 was as early or earlier. Stamp each bar at its opening.
- **Bars stamped at their end.** Another symbol then shows one bar early. The run warns where it can see it. If a market never closes and your file stamps each bar at its end, the run takes the stamp for the bar's beginning and says nothing: every day is read one date late, another symbol shows one bar early, and so can the chart's own symbol in a longer timeframe with `lookahead`, in a request inside another one, or beside a second, finer feed that is stamped so, too. Stamp each bar at its opening. For bars of days or longer the exchange's own days beside them do as well, if the run is told the hours (`24x7`); for shorter bars they change nothing. If the file also has bars outside the hours, many gaps or bars of seconds, the warning is `bars_outside_named_hours`, which doesn't speak of early prices.
- **Two kinds of daily files that look alike.** The run reads such a file in the usual way, and one of the two is then a day off. Beside another symbol it can show a price one to four days early, without a warning, as in 1.16.0. On the chart's own symbol a week or a month asked for with `lookahead` can show one chart bar early, and the run mostly warns (`days_stamped_at_a_close`); of a month on a chart of weeks it often says only that the timeframe isn't a multiple of the chart's (`request_timeframe_not_multiple`). So it is on hours with a night apart from the day, if each bar carries the closing time of the trading day before it. A file of one or a few days can hide how its bars are stamped: then any symbol can show a day early, without a warning. If a file holds only two to five days, each stamped at its close, and one of them closed early, a request for another symbol's hours can show the next day's hours, on the other days as well: name the early close in `session_corrections`, or hand in ten days or more. Stamp each day at its opening, or hand in the chart's shorter bars as an auxiliary feed. To check a file, take a Friday whose close you know and look at the time beside it, in the exchange's own time: it has to be Friday's opening or Friday's date.
- **Months that carry the close of the month before.** On hours with a night apart from the day, and with nothing beside them, each such bar counts as the month that ends at its stamp, so `3M`, `6M` and `12M` are made of the wrong months: `3M` was wrong in all 4,502 scripts that we made for it, too early in none. Only the running quarter itself, asked for with `lookahead` and without `[1]`, shows a price of a later month. The run warns (`days_stamped_at_a_close`). Stamp each month at its opening, or hand in the days beside it.
- **Another seller's days, each stamped at the close of the day before, beside a chart of months.** If their openings and closes aren't the chart's own, the run can't tell which day such a bar holds. On hours with a night apart from the day, `3M`, `6M` and `12M` then show the price of the next period's first day one day too early, also without `lookahead`, and mostly without a warning. Stamp each day at its opening.
- **The exchange's own bars of two or three days.** A requested week or month can end one bar early or late. Hand in the daily bars, too, and name every day off of that year in `session_holidays`, New Year's Day among them.
- **Days, weeks or months cut at another place's midnight.** The run sees it by the file's own times and prices: it reads such a file rightly or warns (`days_cut_elsewhere`), on a market that hardly moves in about nine of ten cases. Beside a file of whole days that warning can be wrong if an odd opening or a day off isn't told: name it. The run can't always see the cut, mostly in a file whose rows all lie in summer time or all in winter time: there a day's or a month's close can show one to three hours early, without a warning. On a chart of days beside weeks or months that are cut at midnight UTC, the last bar before a day off that nobody told, or before a holiday that closes at noon, can show the last close of the week or month one chart bar early, also without `lookahead` and without a warning (12 bars in two real files). Name the days off in `session_holidays` and the short days in `session_corrections`, or hand in weeks and months that begin where the exchange's days open. A week or a month that the run makes of such days, the chart's own included, can end with a price from the first hours of the next one, sometimes without a warning. Use the exchange's own bars. With `lookahead` and without `[1]`, a request for `2W` or `3M` on such a file shows the end of the period ahead, as in Pine; but here that end is taken from the first hours of the next one, up to a whole night. No warning comes. Hand in a file of whole trading days.
- **Short files.** Short daily, weekly or monthly files (mostly up to nine days, six weeks or three months, a few up to 35 days or nine weeks) that begin their days at a midnight and not where the market's hours open, whose closes aren't the chart's own, because they come from another seller or from an auction, and that carry no volumes or other ones: too few bars to tell which trading each one holds. A price can come too early without a word. With a timeframe that is written in the script, 1.16.0 was early on more of these files, and where only this version is early it mostly showed an older price or nothing. If the script keeps the timeframe in a variable and writes it again between two requests, 1.16.0 was never early on files cut at midnight in New York or London, and this version can be; but there 1.16.0 mostly showed days of its own, made of the chart's bars, and not the file's, or it stopped. Leave such a file out, and the run makes days, weeks and months of the chart's own bars; or hand in a longer one. The same holds for a file of whole days, weeks or months that only carry another place's midnight as their stamp: the run warns of most of them, but not of a few with up to 23 days or 20 weeks.
- **The last week of the data.** If the data end inside a week, the last bar of a chart of weeks can show another market's price from up to a day behind the chart's last day. On hours with a night apart from the day, such as `0845-1345,1500-0500`, a request for days can show the chart's own next trading day on that bar if the data end in front of a day off that nobody told. No warning comes there. If the exchange's file goes on behind the chart's last bar, a request with `lookahead` shows the whole of the last day, week or month on file.
- **Weeks and months dated by their last day,** as many exports date a week by its Friday. A date at midnight is read as the day on which the bar begins. On a chart of days a request then shows an older bar, about a week or a month late, never one from the future, and no warning comes. Date each week and month by its first day.
- **A Sunday's short day.** On a chart of weeks or months that is run from daily bars cut at a midnight, a Sunday's short day still counts for the week that ends there, as in 1.16.0, which left it out only where it was given the list of all trading days; a requested week or month counts it for the week that begins with Monday's session. Daily bars stamped at their openings count for the new week in both. If the place whose midnight cuts the days changes its clocks, a market round the clock has one day too many in that week.
- **A monthly file that ends with the month just closed.** On a market with a night session a month that begins behind a day off opens on the evening in front of that day, so its row in the exchange's monthly file is stamped in the month before. If every day off is named and this row is the last one in the file, a request for `M` on a chart of days or weeks shows the month before it for as long as the file has no later row. It is an older value, never one from the future; 1.16.0 was wrong on most of these bars, too. Leave the row of the running month in the file: then it is right.

#### Rare price files

We have met these in made files alone. A value is an older one, one bar late, or missing; where one can come early, the line says so. Bars stamped at their openings avoid nearly all of them.

- Beside daily, weekly or monthly files that are cut at another place's midnight or stamped at the close before, a request can show an older row than it should.
- On a chart of weeks a request can show the week or the pair of days before, or nothing on its first bar, if a Saturday traded that nobody told, or if the other file dates its bars otherwise than the chart.
- On a chart of weeks that the run makes of days cut at another place's midnight, a requested week can show the chart bar's own close, or the week before, on the first or second bar of the run.
- `5D` with `lookahead` on a chart of three months joined from a file of months, with a daily file as second feed, on hours such as `0845-1345,1500-0500`, shows the close of another five days on some bars when several days off are named by nobody, never one from behind its own quarter. The run warns with `weekday_without_bars_counted`.
- On a chart of weeks whose second feed of days begins some months later than the chart, `2D` and `3D` can be a neighbouring pair of days until the year ends, if there was a day off in between: a wrong price in 430 of 4,502 scripts that we made for it, too early in none. Only the running pair itself, asked for with `lookahead` and without `[1]`, can be the next one, too early (19 of 1,498). No warning comes. Let the second feed begin with the chart.
- `time` in a request for the chart's own timeframe is the file's stamp where the exchange's bars are stamped otherwise than the chart's. In a request for weeks, pairs of weeks or quarters it can be the opening of a day beside the right one, around a day off or on a file stamped at midnight. The prices are right.
- Where a file cuts its days at one hour of UTC that is the exchange's midnight in summer only, a request for the chart's own week that a script makes while it runs shows the chart bar itself around the Sunday on which the clocks go forward. Write the timeframe as a fixed text.
- Where the exchange's days or weeks are cut on a date without trading, such as a Sunday at noon, and the first Monday of the data is a day off, the first week stays hidden.
- If a daily file cuts its days shortly before the market opens, and its data begin with the first session of a week or a month, a request for `W` or `M` without `lookahead` shows the file's first day as a finished week or month until the first real one closes.
- If the list of all trading days (`symbol_calendar_days`) begins with the data, and the first bar of the daily file is stamped ahead of the list's first day although it holds that day's prices alone, the run takes it for trading ahead of the list. A request for a week or a month then mostly has no value while the first one lasts. In four of 4,555 files that we made with days cut elsewhere, with the exchange's own months beside them, it showed the first month's own close too early: in one of them by up to three weeks, on hours with a night apart from the day, such as `0845-1345,1500-0500`, with days cut at 22:00 UTC, a chart of weeks, and `close[1]` of `M` with `lookahead`; 1.16.0 had no early price in that one. The run warns (`listed_days_begin_late`). Begin the list a year before the first bar, with every trading day in it and no day off: then none showed one.
- On a chart of one or two weeks that the run makes of a daily file cut at midnight UTC, on hours with a night apart from the day, such as `0845-1345,1500-0500`, with the exchange's own weekly or daily bars as a second file: if the data begin with a week's last evening alone, a request for `W`, also without `lookahead`, shows on the first chart bar, and on this one alone, the close of the whole week that follows, too early. We met it in 5 of 4,555 files that we made with days cut elsewhere. No warning comes. 1.16.0 had no early price there. Leave out the first bar of the daily file: then none showed one.
- If a weekday trades and the daily file has no bar for it, the bar in front of it shows that later date and its close (`time_tradingday`, `time_close("D")`).
- On a chart of several days stamped at their closes, a request for more days can be over a bar too late, or not yet, at the turn of the year.
- If the chart is run from bars of two or three days that are stamped at 00:00 UTC, on a market that trades within one date, such as `0930-1600`, a request for `4D`, `6D` or `9D` shows nothing for its first periods and then holds another number of days than its name says. Stamp these bars at their openings.
- On a chart of weeks stamped at the close of their first day, `time()` and `time_close()` with a zone and empty hours can give `na` or the bar beside.
- On a chart of weeks, `time("M", timeframe_bars_back = -1)` steps to the chart's next week, not to the month's first trading day, when the next month begins inside a week.
- Another symbol's month that begins with a Saturday on which its market traded, or its day in a file cut at midnight UTC whose first hour brought no trade, shows late with `lookahead`.
- Another symbol's month can show up to 60 hours late with `lookahead`: it is cut at a midnight inside a trading session, such as one far to the east, begins there on a Saturday, and the days beside it are whole trading days that only carry that midnight as their stamp. 1.16.0 showed it in time. Stamp the days at their openings.
- On a chart of months that the run joins from days cut at midnight UTC, beside the exchange's own months, a month whose last date is a day off from Monday to Thursday that trades all the same shows that day's close one chart bar early, if this month on file holds the date. The run names it (`whole_session_on_day_off`). Take that date off `session_holidays` then, but leave it there if the next month on file begins with it.
- On hours with a night apart from the day, a request for a shorter timeframe inside one for `D` with `lookahead` can show a price too early on a Saturday that trades and that you didn't tell the run: if the Monday behind it is a day off that trades all the same, and the exchange's daily file has no bar for this Monday and stamps its days at their closes. The run doesn't say so. Hand in that file with its days stamped at their openings, and leave the Monday in `session_holidays`.
- On hours over midnight without a break, such as `1700-1700`, a chart of minutes that requests a longer timeframe of minutes with `lookahead` can show a price too early if the daily file beside it is cut at 22:00 UTC all year. The run doesn't say so. Hand in days that are whole sessions stamped at their openings.
- On hours with a night apart from the day, a holiday that you named as off can trade all the same and count for the next trading day. If the data end on that day and the exchange's daily file goes on behind them, `D` with `lookahead` shows the bar of the day after on every chart bar of this last trading day, too early. The run mostly says so (`whole_session_on_day_off`), but not always. 1.16.0 was mostly right there. End the data one trading day earlier, and leave the holiday on the list.
- If the data end on a holiday that trades and that the run isn't told of, and the exchange's daily file goes on behind them, a request for a week or a month with `lookahead` shows the close of the trading day behind the end of the data, too early, on any chart with hours over midnight. The run doesn't say so; 1.16.0 was mostly right there. Name the day in `session_holidays`, and end the data one trading day earlier.
- One kind of weekly file is worse with the days off named: weeks cut at another place's midnight, such as New York's for a market in East Asia, beside the exchange's own weeks. Where a whole week is off, the first hours of trading behind it lie in front of that midnight, so the file has a bar for the week off that holds these few hours alone. From this bar on nearly every week, and many a month, shows the next one, too early. The run doesn't say so. Hand in weeks of whole sessions, or weeks cut at 00:00 UTC.
- On hours over midnight, such as `1700-1700`, a request for `M` or for several weeks with `lookahead` and gaps, also one with another request inside it, can show a price too early if the exchange's file of months or weeks beside it is cut at 22:00 or 00:00 UTC. The run doesn't say so; 1.16.0 was right there, or stopped. Hand in weeks and months stamped at their openings, or leave that file out.
- One more of two million scripts that we drew at random shows a price too early in a form of its own: hours with a night apart from the day, a chart of several weeks run from daily bars stamped at their closes, a Saturday that trades and that nobody told, weekly and monthly files stamped at midnight, and a request for `M` with `lookahead` inside one for `D`. The run doesn't say so where the timeframes are written as fixed texts; 1.16.0 was right there. Hand in weeks and months stamped at their openings, or leave these files out. Four others show one, too, each in its own form, and the run warns of it: of a trading day that nobody named, or of days cut elsewhere.
- Eight more of these two million scripts show a price too early, each in a form of its own, and the run doesn't say so; 1.16.0 was right in three of them. Five are right when the daily, weekly or monthly file beside the chart is left out; for three we know no way out yet.
- On hours with early and late trade, an evening that trades alone and that you didn't tell can make a request for a shorter timeframe around one for several days with `lookahead` show a price too early. The run doesn't say so; 1.16.0 was right there. Name the days off in `session_holidays` or `session_corrections`.
- On a chart of one or two weeks that is made of the chart's own weekly bars stamped at a midnight, beside the exchange's months stamped at a midnight, `12M` with `lookahead` can show a price too early. The run doesn't say so. Leave the file of months out.
- A weekday without trading that the run isn't told of can make a longer request show a price too early: `2W` or `M` with `lookahead` on a chart of weeks beside the exchange's own days, or `W` and several days on hours with a night apart from the day. The run doesn't say so; 1.16.0 was right in half of the twelve scripts in which we met it. Name the day in `session_holidays`: that was enough in ten of the twelve.
- Where the exchange's months and the chart's days are both cut at the exchange's own midnight, a month whose last date is a Sunday shows its close on the Friday before, too early.
- On a chart of weeks or of several days that the run makes of daily bars, a request with `lookahead` for the chart's own shorter bars, read from a second file, can show an older row, or nothing, beside days off that nobody told and daily bars stamped at their close. It makes no difference whether its timeframe is a fixed text or worked out during the run. The run doesn't say so. Name the days off (`session_holidays`), and hand in daily bars stamped at their openings: both together helped in all 18 cases that we made, one alone didn't.
- On hours with a night apart from the day, days that are dated ahead of their night can show too early if the run has no list of all trading days.
- On hours with a night apart from the day, daily, weekly or monthly files that are cut at a midnight inside or beside the night, and whose openings and closes aren't the chart's own, can show a price too early. The run warns of most of them, because their volumes show the cut (`days_cut_elsewhere`), but not of all: some without volumes stay unnamed. Hand in files that begin where the market's hours open.
- If you give one date an earlier opening in `session_corrections`, and your daily file is cut at midnight UTC inside that evening, the bar of the day before shows its last price some hours too early. The run doesn't say so. Hand in a daily file that begins where the market's hours open.
- On hours with a night apart from the day, beside the exchange's own weeks cut at midnight UTC, a Saturday that trades and that nobody told can make a week show too early, sometimes without a warning. Put that Saturday on the list of all trading days.
- On hours with a night apart from the day, with days cut at another place's midnight and the exchange's own weeks on file beside them, a request for `W` without `lookahead` whose timeframe the script works out during the run can show the last price of the data on the finished days of the running week, up to three days too early: if it has gaps (`barmerge.gaps_on`), or if you mark the last chart bar as still forming (`--realtime-tail`). On Heikin-Ashi bars it shows other values than a written request on such days. The run doesn't say so. 1.16.0 shows another wrong row there, and with a timeframe written as a fixed text it was early itself. Write the timeframe as a fixed text, or hand in whole trading days stamped at their openings.

#### Rare differences from Pine

No strategy is known to meet one of these.

- `time("D", "0930-1600", timeframe_bars_back = 1)`, asked at a time of day outside these hours, is `na`, not the opening of the day before. Ask inside the hours.
- `session.islastbar` in a request for bars of an hour is false on an hour that an early close cuts short, if that trading date has two parts. Read it on the chart.
- `session.isfirstbar` and `session.islastbar` in a request for bars of 180 or 240 minutes are false on the bar that lies over a lunch break.
- `request.security(..., "60", c ? ta.ema(f(), 2) : na)`, with a function `f` of the script's own inside, works the average out on every requested bar, not only where `c` is true. Write the expression out in the place of `f()`.
- `request.security(..., "60", f() * f())`, where `f` always gives the same number, is `na` until the first requested bar has closed.
- `math.random` with a fixed seed runs one number behind, if its number chooses the timeframe of a request from bar to bar.
- `ta.percentile_nearest_rank(source, length, na)` is `na`, not the smallest value of the window.
- `ta.percentrank` and `ta.percentile_linear_interpolation` in an `if`, with a length that grows before that many values are there: the rank is `na` where Pine has a number, and the percentile has a number where Pine has `na`.
- `math.sum`, `ta.stdev`, `ta.vwma` and the middle of `ta.bb` over values that lie thirty digits apart, with a length that changes, are exact here; Pine loses the small values.
- `str.tostring(0.5, "#E0")` is `.1E1`, not `.5E0`.
- `strategy.closedtrades.size` of the rest of a lot of more than 1,000,000,000,000,000 smallest quantities can differ in the last binary digit.
- `time("240", "0200-0200", "America/New_York")` and its `time_close` are an hour or more off on the two bars around a change of the clocks.
- `time("1M", 0, -1)`, the opening of the next month, can name its first weekday where the exchange traded on the Saturday before.
- `input.color(#112233) == #112233` is true; in Pine a color from an input is never equal to one that the script writes.
- `timestamp(year[1], 1, 1)` on the first bar, where the year is missing, names another moment two thousand years ago.
- In a pattern of `str.match` a dot stands for half of an emoji, so `str.match("a😀b", "a.b")` finds nothing; in Pine it finds the text. Write two dots where an emoji stands.
- When an object lies in an array or a map, a list that two of its fields share, or that it shares with its `copy()`, becomes two lists on the next bar; in Pine it stays one there. Set the field again on every bar, as in `b = bins.get(0)` and `b.second := b.first`.
- `request.security(..., "D", close, calc_bars_count = 100)` has its first value when the chart's first day has closed, as without the argument; in Pine it has one from the first bar on, out of the days before the chart. Hand in the exchange's own days from before the chart, and name the first of them (`security_range_start_ms`), as the [guide on requests](docs/pages/mtf.md) says: in our test the request then had a value on every bar. The day that you name holds for every request of the run, also for one without a count.
- A `default_qty_value` below 0.0000001 percent of the equity is taken as written; Pine seems to trade 0.0000001.
- With `close_entries_rule = "ANY"`, a margin call that is found while a daily limit holds is forgotten if a `strategy.close()` already claims every unit. If the script makes that close smaller on the same day, the next day's first margin call can sell another number of units.

## 1.16.0 — 2026-12-10

- A stop or limit entry that opens a full-margin book from flat at the bar's opening print now runs its margin check at the entry before an exit leg the bar reaches only later, as a market entry does; a leg already marketable at the opening print still fills first.
- A full-margin long charged a fixed fee per order is checked again after each margin call on the bar it opened, on the equity with every paid fee charged, and is called again while a deficit remains.
- Schedule the slow multi-day test early in parallel CTest runs (#1315).
- Test peer credentials with user and group IDs above the signed integer range (#1313).
- Give each pytest CTest entry its own temporary directory under the build tree (#1312).
- `time_tradingday` names the date of the bar's trading day, as TradingView reads it, no longer the instant that trading day opens; its value is 00:00 UTC of that date, a time of day not yet measured against TradingView. A session window that ends past midnight belongs to the day it ends on, and a bar outside every window keeps its own date. A session day off the session's day list names the next listed day, so the Friday night session of a Monday-to-Friday session is Monday's; that date is not yet measured against TradingView (#1560). All-day and unparseable sessions are unchanged; exchange holidays are not modelled. (#1384)
- API addition: `source::PineStrategyHost::pine_time_tradingday_calendar` (feature probe `PINEFORGE_HAS_TIME_TRADINGDAY_CALENDAR_V1`) reads `time_tradingday` through the symbol's session calendar: where a calendar day holds the bar, it is 00:00 UTC of the exchange-local date that day closes on, so a night session that opens the evening before exchange holidays names the next open day. With no calendar, or for a bar outside its days, it returns the session-string answer above, unchanged. A run that does not call it is unchanged. (#1385)
- When a held position's bar sends a market add-on entry on the held side, then `strategy.close` orders, then a market entry on the other side, all filling at the next open, the closes now fill first, then the long-side entry, then the short-side entry, each entry sized in call order, as on TradingView. Before, they filled in call order, and under a held short the add-on's zero-length lot was booked as a short lot instead of a long one.
- CI: the release run with the private overlay now runs only what the overlay can make fail (its pinned rows, the two-world registration row, the overlay-reading guard, twin parity and the ABI providers), on a build of their targets only; every public row and stage runs in the release run without the overlay on the same head. (#1535)
- Sessions: with a daily feed installed, an installed symbol calendar now dates the trading day of the feed's final daily stamp, so a week that ends before a non-trading weekday completes on its last trading day even when the data ends inside the night window before that weekday; without a calendar nothing changes (#1533).
- Pine adapter: under `process_orders_on_close`, a carried short's margin follow-up that falls on the bar's close is now booked after the script even when orders rest beside the short, so a `strategy.close` or `strategy.close_all` there buys the units the script saw and opens the follow-up's units on the other side, as it already did for a short with nothing resting.
- The native calendar's fixed grids now follow a host's declared `day_starts_before_first_trade` value, as the timeframe reader does, and keep their retained state per effective stamp lead; with 0, no fixed bucket crosses the roll that the session string's lead marks, so the day's last bucket ends at the close and the closed time after it starts a bucket of its own; a run that declares nothing does not change (#1530).
- A stop entry that reverses a position now receives its fill-bar margin
  check after an inside-bar fill, including on a non-unit point value, so a
  shortfall is reduced on that bar as TradingView does. Not in this release: the margin call on the bar a reversal fills
  at a small quantity (#1516).
- A `request.security` of the chart's own symbol cuts and completes its bars under the chart's day partition only when the chart's own bars date that partition (no "D" feed) or the session is night window first. On any other session a "D" feed's partition stays out of the request, so a sub-day bucket that a mid-day halt cuts short completes on the halt's last chart bar, not on the reopen bar after it; the chart's own daily readers keep the "D" feed's days. (#1519)
- A host can declare with the symbol metadata key `day_starts_before_first_trade` (0 or 1) whether a symbol's day starts at a roll before its first trade; 0 opens the D bar and the intraday grid at the first trade, and leaving it unset keeps the session string's rule (#1526).
- A `strategy.entry` buy stop that turns a short into a long is judged once from the bar it was sent from: when strategy.equity at that close is below the long's quantity times the stop price (margin 100, no commission or a commission per contract, whole units), the order is withdrawn at its first reach inside a bar, no later bar fills it and the short stays open; a funded order fills at its stop on any later bar (#1525).
- CI: the `docs/ci.md` line count is no longer asserted, and the doc-reverts checks are removed: the `doc-reverts`, `doc-reverts-net` and `doc-reverts-tests` preflight stages, `scripts/check_doc_reverts.py` and its three CTest rows.
- `scripts/run_strategy.py --trade-reasons-csv` writes opt-in trade identity
  and close reason rows while leaving `engine_trades.csv` unchanged. (#1476)
- Sessions: a two-window session declared night window first is now recognised from its windows instead of a fixed list of session strings, so a session of the same structure gets the same daily close and trading days; a day mask does not change it (#1524).
- When a short carried into a bar gets a margin call at the open, the engine rechecks margin at the call's fill price. If margin is still insufficient, a second call follows at the next favourable point on the bar's path. The tests use whole-unit lots, three ticks of slippage and a 1% commission. They do not cover runs that process orders on close, recalculate after fills or use the bar magnifier (#1244).
- A declared series origin starts chart script history at the first chart bar it includes. (#1421)
- `ta.stoch` (`ta::Stoch`, `PineFixedStoch`, `SeriesStoch`) now answers positive or negative infinity when its window range is 0 and the source is off the lowest low (a division by zero, which a call such as `ta.stoch(high, low, close, 14)` can reach), as on TradingView, which orders that value by its sign. Before, the previous value was held through it. A zero range with the source on the lowest low (0 / 0) keeps holding the previous value. A fixed-length `ta.sma` (`PineFixedSma`) now reads an infinite source as `na`: it enters no window and the mean of the earlier bars holds, as on TradingView; `ta::SMA` itself and the series-length `ta.sma` keep an infinity in their window. (#1521)
- A default full-equity market reversal on a whole-unit lot grid now holds the position when the next open cannot fund the turn, even when the script follows the entry with `strategy.close` and `strategy.close_all`.
- **Modules built against ABI 6 must be rebuilt.** `PF_ABI_VERSION` is 7 because the public source-adapter placement struct gains the exit's requested percentage, and the loader refuses libraries stamped 6 (#1461, #1462).
- A multi-window session with an installed symbol calendar now clears a
  session-provided last-bar flag when the feed skips a leg's scheduled final
  slot and a later input remains in the same calendar day (#1468).
- With `calc_on_order_fills`, a named market close advances to the next extreme even when it shares the current price, so the following entry waits for the next open after the second extreme. (#1474)
- A short market `strategy.entry` placed while flat, sized at a default percent of equity under
  100, no longer fills at the next bar's opening print when its units cost more there than the
  equity they were sized from, however small the excess, as on TradingView: the order is refused
  there and is gone. Before, an excess under one lot was filled and margin-called at the fill. A
  long market entry placed while flat keeps the previous allowance until it is measured. (#1465)
- A market `strategy.entry` placed against a held position (a turn), sized at a default percent of
  equity under 100, now fills at the next bar's opening print when its own units cost no more
  there than the equity they were sized from, even when the held side's loss leaves the equity
  marked at that print short of them. The margin check at the fill then calls the excess, as on
  TradingView. Before, the turn was refused there and the position was held. (#1465)
- After a run ends, the position a script reads is the real book, not a view kept from the last
  bar. A close that fills at its call under `process_orders_on_close` still keeps the script's
  view of the position from before the close for the rest of that bar while the run is going.
- At an opening print that reaches a held position's own whole `strategy.exit` stop, while a
  `strategy.entry` stop or limit order of the other side waits, the exit now fills first, whole, at
  that print, and no margin call is taken on the position before it, as TradingView does. Before,
  any waiting opposite entry held the exit back, and the open's own margin check called a slice of
  the position first. A waiting opposite market entry keeps the earlier order: the call comes
  first, and a declined turn still suspends the position's brackets.
- A long `strategy.entry` stop order placed while short that fills from flat at a bar's opening
  print (the short closed by its own stop at that print) is now checked for margin at its fill
  when the symbol's point value is not 1, as a market entry placed while short is: it opens with
  its placed size (the short's size plus its own) and the margin call takes the excess there, on
  that bar. Before, no check ran at that fill and the long was held.
- A qualifying full-margin market entry at a non-unit point value can now get its margin check
  at the next bar's open when the run has slippage. This covers entries from flat and reversals,
  including cases with a cash-per-order fee. When the check finds a shortfall after the fill
  and its fee, a margin call runs on that bar.
- Under `process_orders_on_close`, a bar that closes an entry with `strategy.close`, cancels that entry's exit with `strategy.cancel` and then places an opposite market `strategy.entry` with an explicit quantity now opens the entry's own quantity plus the position held before the close at every pyramiding setting, as TradingView does; a second lot on the closed side, from `strategy.order` or `strategy.entry`, closes at the new entry's fill. Before, this held only at pyramiding 0. (#1156)
- With the bar magnifier on the chart's own bars (a synthesized intrabar path), a `strategy.order`
  limit and the limit of a `strategy.exit` priced strictly inside the bar now fill at their own
  price when a later sample of the bar crosses them, as entries already do. Previously they filled
  at that sample's price. A limit at the bar's exact high or low, one the bar opens past, or an
  exit limit its entry's fill on the same bar already puts past its limit (no later sample crosses
  it), fills as before; `calc_on_order_fills` runs are unchanged. (#1265)
- A chart input that completes two intraday request buckets now evaluates both in order.
  The chart reads the newer bucket, with the earlier bucket in the request's history. (#1477)
- After an intraday request bucket has completed, the next bucket now completes on its only
  input when that bar's close reaches the bucket's end. (#1475)
- A run graded against a TradingView range whose tape records `openTradeNumbers` ends where
  TradingView's range ends: the range is [from, to). `scripts/run_strategy.py` fed the chart bar
  that opens at `to`, kept request rows one chart interval past it and wrote an engine entry on the
  bar that opens at a recorded served range's `to`; for such a tape it now feeds the bars that open
  before `to`, stops request rows at `to` and writes no entry on or after the served `to`. A tape
  that lacks `openTradeNumbers` keeps the bar opening at the range end, its request rows and its
  entries. The end-of-range position row is written only when the tape's range metadata
  (`rangeMode`, `openTradeNumbers`) says the tape has one. A tape's last trade row, the fallback
  when no range is recorded, still bounds the feed inclusively. (#1456)
- `strategy.risk.max_cons_loss_days` now judges each day by the change of the strategy's net
  profit, which is charged an entry's commission when the entry fills, as TradingView does. The
  day an entry fills with a commission loses that commission, and the day its trade closes books
  the rest of the trade. On daily bars one losing round trip (entry at one open, close at the
  next) is two losing days, so `max_cons_loss_days(2)` stops the strategy after it. Previously
  the entry day counted as flat and such a strategy kept entering. Runs without commission are
  unchanged. (#1449)
- A chart whose history starts before 1970 keeps TradingView's first computed bar.
  `scripts/run_strategy.py` read a recorded first bar before 1970 (a negative UTC millisecond
  value) as absent; it now reads it as a time, as it reads one after 1970. The run declares that
  bar as its `series_origin_ms`, and a run whose feed starts on it opens its trading window
  there, so an order placed before TradingView's first entry is live as it was on TradingView.
  A first bar recorded as 0, the epoch, is read as a time too. (#1450)
- On a session with two legs that each start their own intraday grid (a night leg across midnight,
  then a day leg), a `request.security` timeframe of `"1440"` now closes one requested bar per leg,
  as TradingView does: the night leg and the day leg each close their own bar. Before, one
  requested bar covered the whole session day, so a series counted in requested bars filled half
  as fast. `timeframe.change("1440")` now also changes at the day leg's first bar. Sessions whose
  legs do not start their own grid (one leg, or a midday break), timeframes shorter than a day,
  timeframes in minutes longer than a day and `"D"` requests are unchanged. (#1383)
- With `process_orders_on_close` and pyramiding 0, an opposite `strategy.entry` with an explicit
  fixed `qty`, called after a same-bar `strategy.close` of one lot while a lot opened by
  `strategy.order` is still open, now reverses as it does with the default quantity: it closes the
  lots that close leaves and opens its own quantity on the other side, as TradingView does. Before,
  it transacted only its own quantity and could leave the position flat. (#1155)
- Resting limit entries crossed between bar samples fill at their tick: buys round down and sells up.
- With `calc_on_every_history_tick` and no bar magnifier, a daily, weekly or monthly chart walked
  on its own bars now runs a bar outside the declared session at its open, high, low and close.
  Previously that bar refused the run with "history tick chart interval unavailable". (#1426)
- When the Pine adapter refuses an invalid run spec, the error names the field when known, for
  example "Pine adapter produced invalid native run spec field session" for a session that does
  not parse. The failure code and its arguments stay the same. (#1425)
- `time()` and `time_close()` now stop with TradingView's error when a window in the session
  argument has extra text after its end clock, unless that text starts with `:`. The error names
  the whole argument for a single window and the first offending segment in a comma list.
  Other sessions read as before. (#1432)
- A marketable exit limit that becomes active at a bar extreme now fills at that extreme's nearest chart tick.
- A market entry placed after that fill now advances to the next point on the bar and uses its fill price for sizing.
- A named FIFO order to close the whole position keeps its original quantity when a margin call fills between its placement and its fill on the same bar. Any excess opens a position on the other side with the close order's comment. (#1409)
- The live engine layout stamp `PF_STREAM_ENGINE_LAYOUT_VERSION` advances from 12 to 18: to 13 for exact waypoint execution (#1223), to 14 for the extreme-window option (#1224), to 15 independently for the second auxiliary feed (#1339) and for the distribution sample the intraday loss walk records at each bar point (#1262), to 16 where the two 15 raises merge, to 17 for the first-window tie rule of `ta::HighestBars` and `ta::LowestBars` (#1329) and to 18 for the nominal date a session day keeps under a multi-window weekday mask (#1391). Rebuild live strategy modules against the matching engine headers.
- The live engine layout stamp `PF_STREAM_ENGINE_LAYOUT_VERSION` advances from 18 to 19 for the sampled run-up and drawdown that pyramid lots and trade rows keep for the per-trade percent reads (#900). Rebuild live strategy modules against the matching engine headers.
- The live engine layout stamp `PF_STREAM_ENGINE_LAYOUT_VERSION` advances from 19 to 20 for the stamp lead that the native calendar's fixed grids keep as a cell boundary when a declared day roll removes it (#1530). Rebuild live strategy modules against the matching engine headers.
- API addition: `strategy_set_aux_security_finer_feed` (feature probe `PINEFORGE_HAS_AUX_SECURITY_FINER_FEED_V1`) installs a second auxiliary feed beside the one `strategy_set_aux_security_feed` installs: strictly finer than it and dividing it. It serves the same-symbol `request.security` calls with lookahead off whose timeframe is finer than the first feed's and a whole multiple of the second feed's (a `"5S"` call beside a `"1"` feed); without it such a call reads `na` on every bar, as before. A run that does not install it is unchanged. `scripts/run_strategy.py` reads the pair `aux_security_finer_ohlcv_csv` / `aux_security_finer_input_tf` and reports the file's identity beside the first feed's. (#1339)
- API addition: `pineforge::ta::ExtremeWindow`, a construction option of `ta::Highest`, `ta::Lowest`, `ta::HighestBars`, `ta::LowestBars`, `ta::Range`, `ta::Stoch` and `ta::WPR`. `BarRing`, the default, keeps the bar window; `CallWindow` keeps the values of the last `length` calls of one call site. `FirstCallBound` in `pineforge/source/pine_ta_length.hpp`, which builds a fixed-length TA object on the first execution of its call site, builds these objects with `CallWindow`. (#1224)
- A strategy that declares `calc_on_every_history_tick` now runs on a daily, weekly or monthly chart walked on its own bars without the bar magnifier. Each bar is one interval of the symbol's session calendar, and the script runs four times per bar, at its open, high, low and close, as it already did on a second or minute chart. Before, such a run was refused with "history tick input or calendar interval unavailable". An input bar that is not exactly one chart interval is still refused ("misaligned chart input"), and a daily, weekly or monthly chart with the bar magnifier is still refused. The corpus grader, `scripts/verify_corpus.py`, now reads the `1D`, `1W` and `1M` input clocks of such runs and grades their trades instead of reporting `NOT COMPARED`. (#1349)
- On daily, weekly and monthly charts that calculate on every history tick, a market order placed during an intrabar execution (at the bar's open or at one of its extremes) now fills at the price of that execution's point, as TradingView fills it; before, it filled at the next point's price. An order placed by the bar's close execution still fills at the next bar's open, and intraday charts are unchanged. (#1354)
- On an intraday chart whose first bar is the run's declared `series_origin_ms`, a `ta.ema` inside a fixed-timeframe `request.security` now warms up as TradingView's does (na for `length - 1` requested bars, then their simple average) instead of seeding from its first value, in both cases that seeded it before: a request finer than the chart, and a request on the chart's timeframe or a coarser one whose request feed holds no bar before that first bar. A first entry that waits for it lands on TradingView's bar (#1359)
- On intraday charts that calculate on every history tick and are walked on their own bars without the bar magnifier, a market order placed during an intrabar execution now fills at the price of that execution's point, as TradingView fills it; before, it filled at the next point's price. (#1356)
- On a chart walked on its own bars without the bar magnifier that calculates on every history tick, intraday, daily, weekly or monthly, a market order placed during an intrabar execution (at the bar's open or at one of its extremes) now also fills at that execution's own point, not only at its price; before, it was matched at the bar's next point. Measured on TradingView with owned scripts (2026-12-07, 1-minute). An exit waiting for such an order's fill is released one point earlier than before (not measured). Unchanged: `calc_on_order_fills`, `process_orders_on_close`, the bar magnifier, and an order placed by the bar's close execution, which still fills at the next bar's open. With `calc_on_order_fills` or `process_orders_on_close`, such an intrabar order still fills at the price of its execution's point but is matched at the bar's next point, as before; the point in those modes is not measured. (#1361)
- Corpus: 240 TradingView trade lists refreshed (2026-12-05), one kept for a script input the export cannot carry; the parity baseline is re-recorded and the codegen pin moves forward (#1327, #1337).
- Margin call at a reversal's fill: when a market order turns a short into a full-margin long at a bar's opening print on a contract whose point value is not 1, and the fill leaves the account short of the long's margin, TradingView closes part of the long by a margin call at that fill price (one contract when the shortfall is under one contract's margin), and the engine now takes the same slice there, also when other orders rest beside the reversal (#1357).
- The corpus grader (`scripts/verify_corpus.py`) pairs entries opened on one bar, in one direction and at one price by quantity before list order: the engine entry with the same quantity first, then the nearest quantity. The nearest price still decides first.
- A `strategy.exit` placed with its market entry, whose stop and limit fall on the same tick, now fills the stop, with the script's slippage, when the entry's bar opens on that tick; it used to fill the limit at its level. This is measured on TradingView on both sides with an owned script (2026-12-06). Every other bracket keeps its order. Unchanged in these modes; not measured: `process_orders_on_close`, `calc_on_order_fills`, an intrabar feed, a working priced entry, an exit placed on an earlier bar waiting for this entry. (#1376)
- `strategy.risk.max_cons_loss_days` can count each session leg as its own day, as TradingView does on a two-leg session such as `1500-0500,0845-1345`: a run that sets the syminfo string `session_legs` to `leg` (`strategy_set_syminfo_string`, or `runtime_overrides.session_legs` through `scripts/run_strategy.py`) makes the night leg and the day leg of one trading day two days for that rule, and a leg's closed trades decide whether it is a losing day. Without the key, or with `day`, the rule keeps the trading day, as do the intraday-loss rule and every other daily rule but the filled-order cap of the next entry. (#1382)
- `strategy.risk.max_intraday_filled_orders` counts each session leg as its own day under the same setting: with `session_legs` set to `leg`, the night leg and the day leg of one trading day each start a new count, and a night leg that crosses midnight keeps one count. This is an engine opt-in; TradingView's count for this rule per session leg is not measured. Without the key, or with `day`, the cap keeps the trading day. (#1364)
- ABI: the C ABI is unchanged. In the public C++ headers, `PineRiskState` gains `cons_loss_legs` (#1382), `CapConfiguration`, which `IntradayCap` holds, gains `per_session_leg` (#1364), and `SourceDayLedger::last_loss_day`, which nothing set, is renamed `cons_loss_leg_key` (#1382).
- With `process_orders_on_close` and `calc_on_order_fills` off, two same-bar close forms now fill as on TradingView. A `strategy.close(id)` that closes all of that id's units, called before a market `strategy.entry(id)` at the pyramiding cap, frees the id's slot when it fills, so the entry opens a new trade; the reverse call order stays capped. One `strategy.close` call site run twice on a bar for the same id with no quantity now closes only the units the first call leaves, with the second call's comment. The explicit-quantity forms are unchanged. (#1318, #1319)
- When a reversal entry and a market close of the held position wait at the same open, TradingView fills the reversal first and closes the held short as one trade; the engine now does the same instead of first taking a one-contract margin call off the short (#1372).
- With orders processed on the bar's close, a reversal entry placed after a close of the held position keeps its closing part when the account cannot pay for the entry's own quantity: as on TradingView, it now opens the held quantity on the new side instead of being dropped (#1375).
- Corpus: the regeneration script `scripts/regen_corpus_cpp.sh` walks every case directory, including the one level deeper `special-validation/<category>/<name>/` cases; seven `generated.cpp` files are refreshed for the current transpiler, and the paired codegen pin moves with them (#1388).

### State hashes
- Historical execution at each OHLC point includes the Pine declaration,
  chart checkpoint and point progress, observed points and placement execution
  identities in the source state hash. The default schedule adds no fields
  to that fold. (#1223)
- Setting `NativeRunSpec::exact_waypoint_execution` to `true` includes it in
  the native spec digest and continuation hash. Omitting it or setting it to
  `false` adds no bytes to either hash. (#1223)
- The source state hash folds the session-leg key of the consecutive-loss
  count in the place of a day-ledger field that was never set. Unless the run
  sets `session_legs` to `leg`, the key stays unset and the hash keeps its
  bytes; with it, the key changes at each session leg. (#1382)
- The source state hash folds the filled-order cap's session-leg setting only
  when the run sets `session_legs` to `leg`; otherwise it keeps its bytes.
  (#1364)

## 1.15.0 — 2026-12-02

- **Modules built against ABI 5 must be rebuilt.** `PF_ABI_VERSION` is 6 because `pf_native_run_spec_v1` gains `limit_fill_penetration_ticks` at its end, and the loader refuses libraries stamped 5 (#1161). The live layout stamp `PF_STREAM_ENGINE_LAYOUT_VERSION` is 12. **Known issue (#1041):** no 1.12.x or 1.13.x patch releases are planned; an older `pineforge-live` can misread a strategy library built with other headers under the same layout stamp, so upgrade it and rebuild your modules, which this release's ABI 6 enforces.
- `request.security_lower_tf` reuses the caller catalog position across consecutive synthesized bars. A one-minute `close` request on a 240-minute chart binds the position once per chart bar and still publishes all 240 closes in order. Scripts with a `request.*` call also do less caller bookkeeping on every chart bar. (#965)
- A synthesized `request.security_lower_tf` callback now reads its sub-bar index from the site already located for that batch, saving one ordered lookup per array element. (#965)
- The engine gains the checked source adapter `pineforge::source::PineFixedSupertrend` in `pineforge/source/pine_ta_length.hpp`, for a `ta.supertrend` call whose factor and ATR period are constants or inputs. It stops a run with TradingView's error for a zero or negative factor and for an `na`, zero or negative ATR period at the call's first execution, never at construction: the same error a call with a factor that is not a constant already raised (`PineSupertrend`). For a valid pair it computes the values of `ta::Supertrend`. Code generated by the released code generator does not reference the new type and still computes such a call; the code generator change that uses the type follows.
- The engine gains the Pine source adapter `pineforge::source::PineCci` in `pineforge/source/pine_ta_cci.hpp`. It returns the values of `ta::CCI`, except that a window whose mean deviation is within 1e-10 of zero reads 0, as TradingView's `ta.cci` reads a window of identical values such as three values of 0.1; `ta::CCI` reads about -66.67 there and is unchanged. Code generated by the released code generator does not reference the new type; the code generator change that uses it follows in a later release.
- The engine gains the Pine source adapters `pineforge::source::PineMfi` and `pineforge::source::PineRci` in `pineforge/source/pine_ta_length.hpp`, for the bar on which `ta.mfi` and `ta.rci` give their first value. `PineMfi` returns the values of `ta::MFI` and one value before them: on the call that completes its first `length` calls it counts the first call's money flow on both sides, as TradingView's `ta.mfi` does, so it answers on bar `length - 1`, where `ta::MFI` is still `na`. `PineRci` returns the values of `ta::RCI` from bar `length` on and `na` on bar `length - 1`, where `ta::RCI` already answers and TradingView's `ta.rci` does not. `ta::MFI` and `ta::RCI` are unchanged. Code generated by the released code generator does not reference the new types; the code generator change that uses them follows. (#1029, #1030)
- The engine gains series-length source classes, for a `ta.*` or `math.sum` call whose length is not the same on every bar. Each takes the length as the last argument of `compute` and `recompute`, as `SeriesSma` does. In `pineforge/source/pine_ta_series_ma.hpp`: `pineforge::source::SeriesWma`, `SeriesVwma`, `SeriesAlma`, `SeriesLinreg`, `SeriesBb` and `SeriesBbw`. In `pineforge/source/pine_ta_series_stats.hpp`: `SeriesStdev`, `SeriesVariance`, `SeriesDev`, `SeriesRange`, `SeriesMedian`, `SeriesMode`, `SeriesPercentrank`, `SeriesPercentileLinear`, `SeriesCorrelation` and `SeriesMathSum`. In `pineforge/source/pine_ta_series_osc.hpp`: `SeriesStoch`, `SeriesCci`, `SeriesMfi`, `SeriesMom`, `SeriesRoc`, `SeriesCmo`, `SeriesWpr`, `SeriesCog`, `SeriesRising` and `SeriesFalling`. A length that never changes gives the values of the fixed-length type of the same call, bit for bit, for a call that runs on every bar. A call with another length answers the function over the last `length` inputs the call site has received; `SeriesRange`, `SeriesStoch` and `SeriesWpr` read their extremes as `SeriesHighest` and `SeriesLowest` do. An `na`, zero or negative length and a length beyond a configured lookback cap stop the run with the errors `SeriesSma` raises. TradingView compiles each of these calls with a series value; the values it gives after a change of length are not recorded, so the rule after a change is this layer's own. `pine_ta_series_ma.hpp` also holds `SeriesVwapBands`, for `ta.vwap` bands whose stdev multiplier is not the same on every bar; it has no length and checks no argument. Code generated by the released code generator does not reference the new types; the code generator change that uses them follows. (#1035, #1036, #1037)
- The engine gains checked source adapters in `pineforge/source/pine_ta_length.hpp` for a `ta.*` call whose length is a constant or an input: `pineforge::source::PineFixedLength`, with the aliases `PineFixedRma`, `PineFixedSma`, `PineFixedRsi`, `PineFixedAtr`, `PineFixedHma`, `PineFixedVwma`, `PineFixedMfi`, `PineFixedHighest`, `PineFixedLowest`, `PineFixedHighestBars` and `PineFixedLowestBars`, and `PineFixedDmiLengths`, with the alias `PineFixedDmi` for the two lengths of `ta.dmi`. They stop a run with TradingView's error for a zero, negative or `na` length at the call's first execution, never at construction: TradingView stops each of these calls the same way for a constant and for an input length of 0. For a valid length they compute the values of the type they wrap: `ta::RMA`, `ta::SMA`, `ta::RSI`, `ta::ATR`, `ta::HMA`, `ta::Highest`, `ta::Lowest`, `ta::HighestBars` and `ta::LowestBars`, and the Pine types `PineVwma`, `PineMfi` and `PineDmiReference` for `ta.vwma`, `ta.mfi` and `ta.dmi`. Code generated by the released code generator does not reference the new types and still computes such a call; the code generator change that uses them follows. (#1034)
- The error text the checked fixed-length adapters raise for an invalid length names the call as TradingView does where that differs from the Pine signature: `'y'` for the length of `ta.rsi`, `'DI Length'` and `'ADX Smoothing'` for the two lengths of `ta.dmi` (the second with "It must be greater than 0."), and the function TradingView raises the error in for `ta.atr` (`'atr'->'rma'`) and `ta.vwma` (`'vwma'->'sma'`). `pineforge::source::fixed_ta_length` makes the adapters' check and `pineforge::source::pine_length_wording` holds the names. No existing text changes: `simple_ta_length`, which checks a simple length and the lengths of the earlier checked adapters and of the series-length classes that use it, still carries the argument and function names of the Pine call (`'length'` in `'rsi'`) with "It must be > 0.". The failure code `pine_invalid_argument` and its `function`, `argument` and `rule` values are the same on both paths. (#1034)
- API addition: `pineforge::native_order::LimitPenetrationPolicy` and `stage_limit_penetration_policy()`, the matcher's per-run open rule and stop-limit selection. The run spec, order and trigger layouts are unchanged; `WorkingRequestCore`'s nested `InstanceBinding` holds the policy, so the live layout stamp rises to 12 (#1220).

### Live runner (`pineforge-live`)

- `backtest_fill_limits_assumption` now applies on every live input path (issue #1161): a value declared in the capabilities receipt or reported in the effective settings, the new `execution.limit_fill_penetration_ticks` field of `--native-config`, and `--override backtest_fill_limits_assumption=N`, which takes precedence. A limit order fills only after the price moves N ticks through its limit, as in a batch run.
- A library that cannot report the assumption runs with N = 0 and prints `pineforge-live: notice: compiled strategy cannot report backtest_fill_limits_assumption; taking backtest_fill_limits_assumption as 0` once per run; set N for it with `--override backtest_fill_limits_assumption=N`.
- N must be a non-negative integer; any other value is refused by name before the ledger opens. A native run with N > 0 has its own deployment identity.

### Fixed

- On ordinary historical Pine bars, `backtest_fill_limits_assumption` counts the symbol's minimum ticks and applies to resting entry and order limits, exit limit legs (relative profit legs included) and activated stop-limits. A touch, or an open short of the required distance, leaves the order resting; an open at or beyond the distance fills at the open; a later crossing of the distance fills at the limit. Market orders and a setting of 0 keep their existing fill behaviour (#1220).

- `scripts/run_strategy.py` and `scripts/symbol_calendar.py` read a tape's range record in its `range` spelling too. A `metrics.json` with `"range": {"requested", "returned", "covered"}` gives the range end (`range.requested.to`) and the first bar TradingView computed (`range.returned.from`) that the older provenance records give as `requestedRange.to` and `returnedRange.from`. A tape with only that record was bounded at its `to` date and ran with no series origin. The older spellings come first and read as before; `covered` is not judged; a calendar document written from such a tape has a null `source.channel`.

- `timeframe.change(tf)` with an N-day timeframe (`"2D"`, `"3D"`, …) now reports the opening of each N-day period, N trading dates counted from the first trading date of the year: the periods an N-day `request.security` reads. It answered as `"D"` does, on every trading day. Every other timeframe keeps its answer, a week or month count included: `"2W"` still changes with every week. (#1025)
- `time()` and `time_close()` reading a later bar, of the chart or of another timeframe, now name a scheduled slot of the symbol's session that the feed holds no bar for, when that slot lies between two bars of one trading day on an intraday chart. They named the next bar the feed holds. Without the symbol's calendar, a slot after a trading day's last bar or before its first is still read as the feed's next bar. (#1026)
- Calendar day, week and month boundaries in a named timezone use the offset at the boundary. A New York day can span 23 or 25 hours; session opens and closes, the symbol's day, week and month periods, and the intraday grid that `time()` and `time_close()` read, now use each boundary's local clock. `request.security` intraday buckets, the range-start cut of those buckets, `timeframe.change()` with an intraday timeframe and the session-day count keep one zone offset per UTC date. A zone at UTC+12:00 or east of it (Pacific/Auckland, a fixed +12:00) is now dated by its own local date: its session-day count is one higher than before, and its weeks open on Monday and its months on the 1st, where both opened one day late. A calendar reading whose date, clock value or day boundary is not a millisecond timestamp is refused with one coded error at both ends of the range. (#1065)
- **adapter**: a `request.security` of the chart's own symbol now follows TradingView in four recorded cases.
  - A `ta.vwap` with the default anchor inside the request restarts where the chart's own `ta.vwap` restarts, on the trade day of the chart's native daily bars. Before, it restarted on the nominal session day, so on a symbol whose daily bar spans a halted holiday session and the reopen after it the requested value restarted at the reopen while the chart's kept accumulating. The same holds for the bands form and for the day, week and month period helpers when the requested expression reads them. Runs without a native daily feed and requests of another symbol are unchanged. (#1103)
  - A `ta.ema` inside an hourly request with lookahead off warms up as TradingView's does (na for `length - 1` requested bars, then their simple average) on a range run that has only the chart feed and declares it with the syminfo metadata key `security_chart_only_range`. Before, it started at the first requested value, so a condition built on it could be true before TradingView's. (#1104)
  - The same warm-up holds on such a run for a daily request used as a long or short filter. (#1105)
  - The same warm-up holds on such a run for a daily request on a chart that trades round the clock, read inside a vote of several timeframes. In all three cases runs without the key and runs with a request feed are unchanged, and so are requests finer than the chart and requests of another symbol. (#1109)
- The corpus grader scales the entry price tolerance for pairing trades to 0.15% of TradingView's entry price, replacing the fixed three-unit limit. (#836)
- The corpus grader pairs trades and still-open marks only at equal entry times, choosing the nearest eligible entry price on that bar. The comparison starts at the first pair and ends one hour after the last pair (#836)
- Corrected the parity grading for the historical population reported in [#836](https://github.com/pineforge-4pass/pineforge-engine/issues/836) on 2026-11-11: counting unmatched trades net instead of gross overstated the excellent tier by 10 of 312 reference probes (311 instead of 301) and by 24 of 7,989 graded probes. The trade data is unchanged. Measured on 2026-11-19 on the pinned reference corpus (93d956a2): 303 excellent and 8 strong with one declared anomaly, where the net count gave 311 excellent and 0 strong; all 312 pinned trade outputs still match their baseline hashes.
- The corpus grader counts every unmatched gated trade on either side as a gross mismatch. One engine-only trade and one TradingView-only trade count as two mismatches, so equal list sizes no longer pass the excellent count gate by size alone when any trade is unmatched. The same gross count, divided by the larger gated trade count (zero for two empty pools), supplies the percentage for strong-tier grading and fragmented-FIFO eligibility; thresholds are unchanged (#836).
- The corpus grader reads its inputs as written: a trailing-stop parameter selects the production profile only when the code assigns it (not inside a string or comment, in a comparison or as a switch case); a chart time zone given by name is resolved instead of falling back to UTC+8; entry Signals keep their exact text; feed times before 2001 keep their epoch; and a declared `ohlcv_csv` feed and `bar_ms` interval set the trim bounds. (#836)
- The corpus grader counts coverage and window matches from the trades they describe: a closed trade that shares its entry with an open one stays in the coverage count, two lists with headers only grade minimal and declared overrides now apply to them, a malformed override raises an error, unmatched trades inside a declared trim are counted even when nothing pairs, pairs outside the trim no longer count as coverage inside it, and prices and profit are scored only for entries inside it. (#836)
- Excellent and strong require 99% and 95% of TradingView's trades matched, without the earlier exception for one unmatched TradingView trade. (#836)
- The corpus grader compares prices, quantities and profit exactly at their limits: the 0.15% pairing limit, the nearest-price choice, the 2% quantity band, the 1% profit limit, the price limits of the grades and the identity check use decimal values, and a profit difference is forgiven only as far as the signed exit movement explains it. Relative price errors no longer put a floor of one billionth under the denominator, which had shrunk the error of a quote below a billionth and of a zero price, and FIFO allocation checks prove which entries share a close. (#836)
- On modeled chart bars with `close_entries_rule = "ANY"`, a market reversal that reuses an entry ID now cancels the full bracket placed with an unfilled order if a replacement in the same chain opened the trade being closed. The bracket must omit `qty` and give absolute prices for both stop and limit; one may be zero if the other is positive. An old leg could close the new position on its entry bar. This does not cover partial or tick-distance exits, the bar magnifier, fill recalculations, orders processed on the close or live streams.
- On modeled chart bars with FIFO, a whole bracket placed with an unfilled entry now ends when a market reversal under the same ID closes the lot opened by a replacement in that entry’s chain. The bracket must specify absolute stop and limit prices; one may be zero if the other is positive.
- With finer bars supplied to the bar magnifier, FIFO closes and default order timing, an entry waiting for a close that ends without a fill leaves the pending list before the next script read. The final pending list is correct even when the last bar skips the script.
- With finer bars, FIFO closes and default order timing, replacing a close through the native interface withdraws the entry that waited for its old handle. Repricing the close while keeping its handle lets its fill release the entry.
- When several input bars form each chart bar, a deferred close no longer flattens a position opened on a later chart bar. There is an exception for a same-ID reopen with the bar magnifier and FIFO: in `close(id), entry(id), close(id)`, the last close still targets the single lot reopened at the next chart bar’s open.
- When a reversal stop uses a default size of up to 100% of equity, the affordability check can decline its own opening quantity at placement while the order stays pending. If a protective stop closes the position first, that same reversal can now open the opposite side for the old position's size alone.
- `ta.rci` uses Spearman’s rank correlation, assigning tied prices their average rank. A full, flat window of two or more values now returns `na` because the price ranks have zero variance. Agreement with TradingView’s RCI values is unverified.
- A requested EMA first evaluated when a sparse chart bar is published now uses the same seed as during the original requested evaluation. (#994)
- With a declared series origin, a runtime-selected `request.security` timeframe now uses the requested context's EMA seed. On intraday timeframes such as two minutes, or a single day, week or month, it skips a bucket that opened before the origin. This cutoff does not cover counted months: a `3M` request can use the month's open and admit part of a quarter that started before the origin. (#994)
- An EMA evaluated on another symbol's installed bars now uses the requested context's seed when a series origin is declared. (#994)
- A chart `ta.ema` is now `na` until `length` inputs exist and then starts from their simple average, as on TradingView, with no metadata. It used to start from its first input unless the run declared a series origin or the raw `chart_ema_na_warmup` key. The EMAs inside `ta.macd`, `ta.kc` and `ta.tsi` follow. The rule depends neither on the series origin nor on the `request.security` warm-up, which is unchanged. `chart_ema_na_warmup` set to `0` keeps the first-input seed on purpose, for example for a feed that starts later than the series the reference ran on. Results change for a strategy that reads a chart EMA within its first `length` bars or before the two seeds have converged. (#1014)
- A chart `ta.ema` that a generated strategy computes before the first bar of a batch run (a top-level call with a constant length, in a run with no named timeframe, no bar magnifier and no stream) now takes the same seed as the same call computed bar by bar. It used to start from its first input whatever the run declared, so the two paths disagreed. (#1014)
- `scripts/run_strategy.py` declares the first bar TradingView computed, when a tape's `metrics.json` records it (`rangeProvenance.returnedRange.from`), as the run's series origin: that bar and not the trading window's start, the feed's first bar or `ohlcv_start_ms`. The loaded feed is not trimmed, the `request.security` warm-up is not switched on with it, and a probe's own `chart_ema_na_warmup`, `security_range_start_na_warmup` or `series_origin_ms` wins. A tape without that record, and a run without a tape window, declare nothing. (#1014)
- With fixed market entries and margins off, a buy called after a sell at the pyramiding limit now keeps its reversal quantity at the next open. Dropping the buy could leave the position short or larger than intended.
- A `request.security` site can publish the completed higher-timeframe value on each historical chart bar while its helpers still receive every developing bar and commit history at the real close. (#694, case 5)
- `ta.rci` now correlates average ranks when some prices tie in a nonconstant window. A zero correlation no longer produces a spurious upward cross.
- Repeating the same full named tick exit in a shared OCA group now preserves each bracket’s remaining quantity, including zero. A new opening still gets its full bracket. (#694, case 3)
- On ordinary chart bars with `calc_on_order_fills` alone, a sell stop placed at the tick where an intrabar fill closed a short now waits for price to return to that stop if the next extreme is above it. A rounding difference could reopen the short a bar early.
- On ordinary historical chart bars with FIFO and `calc_on_order_fills` alone, several exits from a named tick bracket can now fill before the script runs again. Every live order must be an eligible leg of that bracket, with no shared OCA group, and another opening's trigger must be reachable on the rest of the same price leg. An unrelated live entry prevents this deferral. (#694, case 3)
- On ordinary chart bars with FIFO, margins disabled and `process_orders_on_close` alone, a limit add in explicit fixed units can now fill at the closing tick after `strategy.close_all(comment=...)` settles during the calculation. The add must be placed in a spare pyramiding slot before that call, survive as the only working entry with no working `strategy.order`, and be marketable at that tick. The close still covers only the carried position.
- When a session's opening fixed chart cell is cut short at the session open, the next bar also opens the session day, and the opening bar also closes it when that next cell reaches the day's close. `session.isfirstbar`, `session.islastbar`, their `_regular` forms and the native session-day facts now equal TradingView's recorded flags when the opening cell is cut short.
- `strategy_pending_order_fill_qty` now accounts for a market close queued by a fill recalculation before a limit order that fills later, and treats a remainder within the fill's quantity tolerance as flat.
- With finer bars supplied to the bar magnifier, a repeated FIFO `strategy.close(id)` no longer closes the new position or prevents a market reversal from opening it. (#966)
- `strategy.cancel`, and an exit call that withdraws its bracket, now also withdraw exit orders that wait for the next bar.
- When market entries with different IDs follow a named close on one bar, an entry that would exceed the pyramiding limit is refused once the entry before it has filled (#993). Still open in #993: with two entries in one direction, an opposite market entry that follows a named close of one of them transacts its own quantity, while TradingView reverses the units that remain.
- After `strategy.close_all()`, a market entry for the other side and repeated named closes on one bar, the entry opens its own size instead of a reversal's (#993). This applies when an order that can open a position was placed on that bar, whatever its side, price or place in the bar; an order with a price was not compared with TradingView. A bar that only calls `strategy.close(id)` and `strategy.close_all()` keeps both close orders.
- `strategy_pending_order_fill_qty` now plans a `strategy.order` that faces an opposite position against what the market closes placed before it on the same bar will leave. It reports the quantity and `close_only` of the fill after a partial or full close, after a close of one entry by name under `close_entries_rule = "ANY"`, and for an order with the default or a frozen cash size (#910, #924).
- With the bar magnifier and `calc_on_order_fills`, a second close of the same id that is called in a fill recalculation now fills at the next intrabar open instead of being lost.
- A `strategy.exit` with prices and a partial `qty` that is called with its market entry from a flat position now keeps its resting orders through the entry bar. This covers a single exit with the default order processing whose prices are not already reached at the open.
- At the open, a market reversal sized in cash or percent of equity is now checked for funding with its contracts at the fill, not with the amount of money read as contracts. A funded reversal no longer suspends the exits of the position that it closes before it fills; a reversal that cannot be funded still does.
- With FIFO and pyramiding above one, spending an entry’s last units frees its slot on any declared quantity step, including 0.25, and when no step is declared. A partial debit still occupies one slot (#694).
- On ordinary chart bars with pyramiding and FIFO, a full named tick exit that omits `qty` and specifies an OCA name prices its orders from the individual entries when their units are unreserved. A fill reduces its working siblings; a later call can reissue an unfilled bracket, while a bracket that fired stays spent (#694).
- With `calc_on_order_fills` alone, a full named tick exit without `qty` or an OCA name keeps each FIFO entry’s fill price and unspent bracket through recalculations. Changing one tick distance leaves the other working leg in place (#694).
- With `process_orders_on_close` alone, a full named tick bracket without `qty` or an OCA name measures its levels from each FIFO entry’s fill at the close. Earlier prices on the entry bar cannot trigger that entry’s bracket (#694).
- When a C++ host makes an exit leg wait for another order, an entry reversal now cancels the hidden leg of the entry it closed. A market opening also withdraws a hidden global exit placed while flat with no pending entry, and switching between a whole-position bracket and per-entry orders withdraws the old hidden leg.
- Reissuing a percentage take-profit over an added entry with the same ID now gives each opening its own order. FIFO can book both fills against the older entry (#810). For the report's case C the engine's list has all 68 rows of TradingView's list and five earlier trades; for its control it has all 52 rows and four earlier trades.
- A historical daily `lookahead_on` projection now keeps the Unix epoch bar in its exchange day, including when midnight falls at a different UTC hour.
- `strategy.entry` now places no order when it omits `qty` under a declared cash or percent-of-equity default of zero. A resting order with the same ID keeps its price and place in the book.
- The observation counters in `ta.atr`, `ta.tr` and `ta.tsi` now stop at 2147483647 instead of overflowing on the next increment.
- When the 2147483647-sample window of `ta.stdev(..., biased = false)` is full, the next valid input evicts the oldest sample. The window stays seeded when that input is recalculated with another valid value or followed by `na`.
- The ABI receipt check now names a missing required option or an unavailable relative command before reporting receipt and compile database files as present.
- The design inventory ignores disabled writes to source lists and names a list it cannot resolve instead of accepting it as evidence of closure.
- A resting stop or limit entry sized in percent of equity that reverses a position now converts its percentage at the fill. Before, when the position had grown to that number of contracts after the order was placed, the order only closed it.
- A timeframe multiplier above the `int` range now reports `pine_invalid_argument`. The security trace also compares timestamps across the full signed range without wrapping a distant forward gap into its one-hour window.
- Before the Unix epoch, calendar fields, week and month opens, trading-day fallbacks and period changes use the day and second containing the bar. An opening outside the millisecond range reports `engine_unclassified_error`.
- `str.format_time` now formats the second containing a negative Unix timestamp, including in named timezones. For example, −1 ms formats as 1969-12-31 23:59:59 UTC. (#938)
- Installing or clearing a `3M` feed leaves `M` and `12M` prices intact. Each monthly request selects its own feed when supplied; `M` and `1M` still share a feed.
- A market entry rebuilt after a full close keeps its OCA group, so its fill still cancels or reduces resting group members.
- An entry whose call names a cash amount of zero or an equity percentage of zero places no order, including when another order closes the position on the same bar.
- The ABI receipt check names unusable CTest commands and malformed receipt arguments. It reports which inputs are present; only CTest results establish which rows executed.
- The design inventory follows kernel registration branches, checks primary rows and executable aliases, and states when no CTest listing was compared. Preflight gives the inventory no CTest listing, so that part reads `NOT COMPARED` there. Of the previously reported kernel release rows, 17 remain outside the comparison's CMake input.
- The design inventory reports missing sources of selected unit registrations and rejects CTest listings with duplicate names, invalid row numbering, or a missing or inconsistent total. A disabled test no longer counts as the witness that closes a design row when a CTest listing is supplied.
- The private-fixture check inspects each discovered Python module, applies skip properties only to the tests they name, and reports when there are no Python programs to compare. It reads Python commands assembled from variables in the same CMake file and reports unresolved command variables as `NOT COMPARED`; it accepts a skip by its text without proving that the skip guards the read, and it does not ask whether a test property stands in an active branch. A row whose name is a variable as well is reported so without failing the check.
- A cash or equity entry now keeps its place beside two fixed entries at the close. At the next open, a budget entry gets its margin check even when an opposite fixed entry is waiting at the same price.
- Replacing a resting entry sized in cash or percent of equity no longer reports its amount as contracts taken from the close ledger. A replaced entry sized in contracts is not changed.
- Preflight accepts a private-fixture skip only from the native-version guard, on a complete line naming one of its missing inputs.
- A bare `:line` citation in a Markdown table now needs a file in its own row. A citation in the preceding row can no longer supply it.
- A code-only commit with an unreadable published page now makes the documentation history walk report `NOT COMPARED`, even when another page can be read.
- The documentation history check now compares a renamed page with its source and reports any unnamed sentence it lost.
- The private-fixture checker now scans Python `-c` test commands for absent files and accepts launchers that only forward their arguments.
- At a bar close, only entries that name contracts enter the fixed-quantity market-pair check. A cash or equity amount no longer inflates the pair's margin cost or its transactions.
- A stop entry deferred behind a marketable buy or rearmed after another entry was stopped out now converts a cash or percent-of-equity amount named in its call at the eventual fill. An entry sized by the strategy declaration keeps the quantity it froze when it was placed, at the signal price or, when it was not yet marketable, at its stop price.
- With an intraday filled-order limit, an opposite entry that follows a full close at the same price now spends the cash or percent-of-equity amount named in its call on the new position. An entry sized by the strategy declaration keeps its frozen quantity.
- A market entry queued behind a full close on the same bar now converts a cash or percent-of-equity amount named in its call at the opening fill. An entry sized by the strategy declaration keeps the quantity it froze at the signal.
- Pending entry orders keep cash and equity percentages in their typed request fields; they no longer report those amounts as fixed contracts before the fill.
- C/C++ and Python citations must find the claimed code outside comments. A pinned C/C++ citation can still identify a comment explicitly.
- The documentation anchor check reports when it finds no citations.
- Preflight now lists both documentation history checks as skipped when HEAD is the tip of main and there are no commits to compare.
- The documentation history check reports an unreadable Git page instead of treating it as empty.
- Replaying a documentation change now adds supplemental messages to the commit messages. A per-commit check accepts only that commit's message, and a quote must fit within one message.
- The documentation history check reports when it has no commits or pages to compare.
- The ABI receipt check now refuses an empty CTest registry. The verifier’s private-fixture label comparison now includes tests registered by the CMake glob.
- The design inventory now reads included CMake test registrations and reports compiled rows in a kernel CTest listing that the inventory missed.
- The private-file read check now examines Python tests registered in included CMake files and reads their skip properties.
- `ta.mom` now keeps the previous source when the current bar is recalculated to or from `na`.
- `ta.roc` now measures the percentage change from the correct earlier value when a recalculated bar gains or loses its source.
- `ta.rising` now checks the last valid sources when the current bar changes to or from `na`.
- `ta.falling` now checks the last valid sources when the current bar changes to or from `na`.
- `ta.cci` no longer loses a price from its mean and mean deviation when a recalculated bar gains or loses its source.
- `ta.rci` no longer overwrites an earlier rank input or leaves `na` among the prices after a recalculation.
- Both forms of `ta.variance` now use the last valid samples after a recalculation to or from `na`.
- `ta.dev` now preserves the samples used for mean deviation when a recalculated bar gains or loses its source.
- `ta.median` now takes the median of the correct window after a recalculation to or from `na`.
- `ta.mode` now restores the previous frequencies when a recalculated bar loses its source and counts a newly available source once.
- `ta.wma` now restores the previous weighted window when a recalculated source becomes `na` and appends a previously missing source at its proper weight.
- `ta.hma` now recalculates all three weighted averages when a bar changes to or from `na`, including during warmup.
- `ta.vwma` now restores both rolling sums and their source/volume pairs when either input changes to or from `na` on a recalculated bar. Replacements between complete pairs on a bar with no missing input keep their previous rounding.
- Lengths at the int limit no longer overflow in `length + 1` or `left + right + 1`: `ta.ema`, `ta.mom`, `ta.roc`, `ta.rising`, `ta.falling`, `ta.percentrank`, `ta.pivothigh` and `ta.pivotlow` with a length of 2147483647, and `ta.valuewhen` with that occurrence limit. A negative `ta.valuewhen` occurrence returns `na` instead of reading outside the kept values. Other lengths are unchanged.
- `ta.stdev(..., biased = false)` recalculated on the same bar now gives what a run over the bar's final value gives when that value changes to or from `na`, and no longer overwrites the previous bar's value or writes `na` into the window. Recalculations between two valid values are unchanged.
- For C++ callers, `ta::StdDev(0, false)` now returns `na` on recalculation without removing a value from an empty window.
- At length 2147483647, `ta.rising` and `ta.falling` now compare adjacent values in a full window, and `ta.percentrank` counts preceding values without overflowing the window bound.
- `ta.rci` now evaluates its denominator in double precision, avoiding integer overflow from length 1291. Shorter lengths are unchanged. Computing a group’s average rank now also avoids integer overflow from length 1073741825.
- When a C++ host makes a global exit leg wait for another order, a Pine entry reversal now cancels the leg even if it is hidden. If cancelling its parent already ended the leg, the reversal no longer records an extra `NotWorking` event.
- A buy stop accepted while flat that later reverses a short now removes the short’s pending margin call. The same rule applies when a sell reverses a long.
- A market entry now arms both legs of a `strategy.exit` that mixes prices and ticks at its fill (#694).
- On chart bars with pyramiding and the default order schedule, `strategy.exit("X", "L", profit = 50000, loss = 50000)` gives each opening of `L` its own bracket when no other exit has reserved its units. FIFO can book the close against an older trade (#694).
- A historical `lookahead_on` request can opt into the day's final close from its first bar; a request that does not opt in keeps the running close (#694).
- A fixed entry requested while already flat now retires the prior position’s visible brackets and margin calls if its fill closes that position and opens the opposite side.
- Before the Unix epoch, a four-hour bar on `0900-1130,1230-1530` now includes the 12:30–12:59 inputs and completes at 13:00 when the next input is unknown. The fixed completion clock follows the same rule.
- Before the Unix epoch, a supplied chart close can now complete a sparse intraday bar or an OTC calendar bar on its last input. A zero chart close still means unknown.
- A partial stop placed after two 50% tick targets on a three-contract market entry can now close the remaining contract on its first crossing.
- A price stop placed behind waiting percentage targets on a cash-sized market entry now closes the contracts the targets leave after rounding at the fill price.
- On Hong Kong's `0930-1200,1300-1600` session, the public C++ `TimeframeAggregator` now includes the 11:57 input in the 11:00 hourly bar built from 7-minute inputs starting at 09:30. It previously published after eight inputs at 11:50 because it rounded the number of inputs per hour down.
- `KahanWindowSum::count()` now stops at 2,147,483,647. Fixed-length sums, moving averages, RSI, MFI, CMO, OBV, NVI and PVI no longer repeat their warm-up or first-value behavior because a counter overflowed.
- Installing or clearing a native security feed now rejects malformed timeframes such as `badM` and `3551xW` with `security_feed_refused`, leaving existing feeds intact.
- When the broker reads a v1 strategy receipt for host FX, it now requires a `declarations` object even if `currency` is unresolved. A missing or non-object `declarations` stops the run before the first bar callback with `strategy_library_incompatible` (reason `capabilities_receipt_invalid`) (#990).
- Calendar day openings now round down before the Unix epoch. At −1 ms, the UTC day starts at midnight on December 31, 1969. If the opening cannot fit in a signed 64-bit millisecond timestamp, the engine reports `engine_unclassified_error`.
- `BacktestEngine::release_run_results()` and `strategy_release_run_results_v1()` let callers close the trade ledger, report scratch, and native command history after the last result read without destroying the handle. The closed trade count remains available, and further trade row, report, or journal reads refuse until the next run. An active run or stream refuses the release.
- Clearing or installing `3551W` no longer removes or replaces monthly prices. Without its own feed, the request groups bars by 3,551 weeks.
- Reversing a position now keeps the profit target and stop of a resting entry on the newly opened side, even if an earlier trade used the same entry ID on the side that just closed (#964).
- Intraday bars built from finer inputs on `1800-1700` count from the 17:00 exchange-time stamp. On a New York chart the first traded 45-minute bar opens at 17:45 and the first 240-minute bar opens at 17:00; both take their first input at 18:00. The same grid is used for live tick-built bars, and the Pine live runner's confirmed-bar startup restrictions still apply. (#985)
- The 17:00 day stamp now requires the exact `1800-1700` window list, with or without a day mask. On `1800-1700,1720-1740`, the timeframe and native clocks both label the first four-hour bar 18:00; the timeframe clock previously labelled it 17:00.
- `scripts/run_strategy.py --runner docker` now passes the symbol's declared quantity step and minimum contract size (`qty_step` and `mincontract`) to the strategy as separate values. On a Docker run that declares either value, an explicit entry quantity is truncated to the lot size, and an entry sized at 100 percent of equity can fill when the truncated quantity is affordable. Before either the Docker or ctypes runner starts, `scripts/run_strategy.py` checks these two keys in the input document, both directly under `runtime_overrides` and inside `runtime_overrides.syminfo_metadata`. Each must be a positive finite JSON number or `null` (not declared). An invalid value stops input resolution and names the key, for example `runtime_overrides.syminfo_metadata.qty_step must be a positive finite number`. A `qty_step` given directly takes precedence over the nested value. For `mincontract`, the nested value takes precedence, followed by the direct value, then the lane's `PINEFORGE_VERIFY_QTY_STEP`. The lane hint is ignored if it is not a positive finite decimal number, with an optional exponent. With no step or minimum from either source, the run has no lot grid. With only a minimum, Docker also passes it as `qty_step`; ctypes uses the same grid but leaves the `qty_step` metadata unset (#716).
- `detect_timeframe` now measures the gap between consecutive bars without overflowing when their timestamps lie far apart on opposite sides of zero; such pairs could give a wrong timeframe. Pairs that are equal or out of order are still skipped.
- TA length and Keltner Channel argument errors without a bar context now begin `Error before the first bar: `. Map capacity errors use the same prefix and report `bar_index: -1` without a bar context, including during native run preparation and startup. (#933)
- `pf_version_get().commit_sha` now returns an empty string when the build's Git SHA is unavailable (#929).
- The native accepted-input lookup now returns the completed input interval for either label the native calendar admits for the latest accepted input, its nominal open and its scheduled eligible open. Before, it refused an eligible open later than the nominal open, so the clipped opening of a split-session period never resolved (#718).
- A timeframe whose count of minutes, days or weeks has more seconds than a 32-bit `int` holds no longer overflows into a wrong length. A minute count from `35791395` (about 68 years) up, and a negative count past the same limit, are now refused like a count past the `int` range: the timeframe parser stops the run with `pine_invalid_argument` (argument `timeframe`, rule `unparseable`), and the `request.security` registration check maps that to `request_timeframe_invalid`, as it already did for such a count. A week count from `3551W` up is calendar-only, as a day count from `24856D` up already is. Before, `time()` and `time_close()` could read `71582789` as a 44-second timeframe, and `request.security` could take `-35791395` for a 68-year one.
- With `--native-event-retention window`, the runner's equity-curve scratch file no longer goes to the system temporary directory when the ledger's directory cannot hold an unnamed file: the curve stays in memory and the runner says so (#925).
- `--native-event-retention window` on a module that does not declare the engine layout stamp now prints a warning that the option is not applied, and the checkpoints are stored as they are without the option (#926).
- A report spool failure while the runner rebuilds a report checkpoint at startup now prints the warning that the settled rows stay in memory (#927).
- A failed unlink of the fallback spool file is treated like a spool that cannot be created: the rows stay in memory and the runner warns once, and no named spool file is left behind (#928).
- The runner's atomic service file writer now retries a refused unlink of its temporary `.new.` file once and reports it once on stderr, instead of leaving the file behind without a message; an install that succeeded stays a success (#946).
- With `--native-event-retention window`, a report checkpoint at cursor 512 or below is no longer built as a whole JSON tree: every checkpoint of such a run is folded through the spooled arrays, so a payload above 1 MiB is written into its row in pieces, stored as a BLOB with the same bytes, at any cursor (1.14.0 did that only above cursor 512). In the measured case (512 inputs of 1,000 bars, a 26.7 MiB checkpoint) the checkpoint raised the runner's peak resident memory by 441 MiB before and by 0.66 MiB now. A run without the option, and a payload of 1 MiB or less, are unchanged (#961).
- The calendar exporter `scripts/symbol_calendar.py` now checks the calendar document before it writes its destination file, so a calendar whose final session is invalid is refused without leaving a file behind that the reader would reject (#952).
- Series-length `ta.sma` now carries the same running sum and correction as fixed-length `ta.sma`, as recorded on TradingView in November 2026. Before a source enters, it removes or restores older sources oldest first. Both forms recover `DBL_MAX / 3` for `DBL_MAX, DBL_MAX, -DBL_MAX`; if exact recovery cannot return a finite sum, they add the active sources newest first. Rebuild C++ callers that store `SeriesSma` (#935). That result can be infinity or `na`: the recovery covers only windows whose own sum is finite.
- The optional simple-average seed for `ta.ema` rounds the exact sum of its values once before dividing, and now recovers a finite sum after an intermediate overflow: `DBL_MAX, DBL_MAX, -DBL_MAX` seeds to `DBL_MAX / 3` instead of positive infinity. When the exact sum is not finite, the values are added newest first and the seed can be infinity or `na`.
- Fixed-length `ta.sma` and `math.sum` now carry rounding errors separately when a source leaves or enters the window, matching TradingView on bars where rounding the exact window sum gave a different result (#964).
- The internal C++ layouts of `ta::SMA`, `ta::StdDev` and their sliding-window sum changed. Rebuild C++ objects that were compiled against older headers (#964).
- The documentation pages `docs/pages/abi-stability.md` and `docs/pages/report-schema.md` now identify stream layout 5 as the value the 1.14.0 header defined, where three sentences said 4 (#923).
- Correction to the 1.8.0 notes. The 1.8.0 entry that begins "Strategies that reversed on an entry id the other side had used before" named percentage exits, and no `strategy.close` call, as affected. In v1.1.0 through v1.7.0, while the reversal's new lot was missing from its entry, the engine also dropped, without placing it, a `strategy.close` by that entry id unless the call was a default FIFO close: a close given `qty` or `qty_percent`, a close that fills immediately (`immediately = true`), and any close by that id under `close_entries_rule = "ANY"` were dropped. A `strategy.close` by that id with no `qty`, no `qty_percent` and no immediate fill, under the default FIFO rule, was not dropped this way: without `process_orders_on_close` it is sized from the id's own close ledger, which the defect did not erase. The new lot was not always missing whole. After a reversal that opened a short position, and after a `strategy.order` that crossed zero, the entry lost only as many units as the reversed side had held under that id. Where that was at least the size of the new lot, the entry held no units and those closes were dropped, except under `process_orders_on_close` or while an entry by that id was still pending. Where it was less, the new lot kept only its excess over it, so under the default FIFO rule a `qty_percent` close and a `strategy.exit` bracket by that id were placed, sized from that remainder. 1.8.0 fixed all of these together; nothing changes in this release (#632).
- For historical `request.security()` calls with `lookahead = barmerge.lookahead_on` on a fixed timeframe higher than the chart's and not a multiple of it, a missing native feed bar could previously yield an incomplete aggregate or a value built from another period's inputs. On chart bars with finer inputs, when no historical chart projection applies, both gap settings now use an aggregate of the finer bars that cover the missing period. If that period has no finer bars, `barmerge.gaps_off` carries forward the last value and `barmerge.gaps_on` leaves the value missing (#718).
- Fixed-length `ta.sma`, `math.sum`, and the `ta.rma` seed now recover the finite window sum when intermediate additions overflow before cancellation. The same correction applies to the source sum used by biased `ta.stdev`.
- A calendar day, week or month boundary in a non-UTC time zone that falls exactly on Unix second -1 (1969-12-31 23:59:59 UTC) is now kept: a conversion result of -1 counts as a failure only when the system conversion also reports an error.
- When the local-time conversion of such a boundary fails and no retry is left, the run now stops with the coded run failure `engine_unclassified_error` instead of continuing with a boundary of -1000 ms.
- The calendar day boundary no longer prints a warning on stderr when local midnight cannot be converted and a later hour is used.
- A native fixed-timeframe subscription reports `Confirmed` when its last contributing feed bar closes the bucket, and also for a bucket that no feed bar falls in, such as a session-end sliver, when the bar that covers it reaches its close. It reports `LazyComplete` when a primary input reveals a close without a closing feed bar, including when its slice carries no auxiliary bars. Historical lookahead still delivers on the first contributing slice. The fixed subscription checks the accepted input's index and label before delivery, honoring calendar aliases and the exact accepted provider label, against the interval captured when the input was accepted, so a host that edits that interval in its input callback cannot make a changed label pass. A mismatch stops the run with `native timeframe subscription input identity mismatch` (#718).
- A realtime confirmed input is now also accepted under the nominal label of a successor whose opening a break or a session start clips, for example 16:30 for a slot that opens at 17:00 after a 16:00 close. Before, only the clipped label was accepted and the nominal one was refused as an in-session gap (#718).
- A stream that ends on a partial slot with `stream_end(true)`, on a chart whose script and input timeframes are equal, now treats that last calculation like every other one. The equity extremes and the peak position size include it under every report policy except a host that marks its own points, and a kernel-recorded stream also gains that calculation's equity point and, when hash recording is on, its broker-state hash row. A book read failure at that last calculation now fails the stream under every report policy, as it does at any other calculation. Affected: kernel-recorded streams that end on a partial slot, and host-recorded ones in their equity extremes and peak position size only; measured on 1.8.0 through 1.14.0 for the missing equity point and hash row and on 1.14.0 for the rest, and releases from 1.0.0 have the same code path (by reading, not measured). The report had one equity point and one hash row fewer than documented, and left that last calculation out of its final equity, its reported open profit, equity extremes and peak position size (a new drawdown, run-up or peak position size set there was missed); ratio metrics differ by the weight of one observation (about +0.6% for Sharpe and Sortino on a 3000-slot stream, larger on very short streams or when the last price moves far); trades, fills, positions and net profit are unchanged (#718, #984).
- While an input is being consumed, the native accepted-input lookup now also answers the exact label that input arrived with, so an off-grid provider label (a `FeedTolerant` run) resolves to the interval of its slot; before, such a label returned no interval. The Pine adapter's fixed-period `request.security` clock reads the same lookup, so it now observes those inputs where it used to skip them (#718).
- The fixed clock of a fixed-timeframe subscription, and the Pine adapter's fixed-period `request.security` clock of a request with lookahead off, now seat an input label that is not traded time on the next traded instant, and delivery keeps the accepted label: a label that precedes its slot's first traded instant, such as the nominal label of a slot that a break clips, is seated on that instant, and a provider label that lies inside a break after some traded time of its slot is seated on the start of the next traded span of its session day. An input whose seat reaches its horizon, because the next input arrives before the slot trades again, is not observed and does not start the clock. Before, a clock that was first seated on such a label stayed inside the break, where its first close never advanced it, so the subscription or the request site published nothing from then on (#718).
- `BrokerStateHashSink::s`, the string writer a host calls in its `hash_host_extension`, now takes `std::string_view` instead of `const std::string&`, so writing a string literal no longer builds a temporary `std::string`. This is a public signature change. A `std::string` and a string literal compile as before, a `std::string_view` is now accepted, and a type with a `string()` member is written through that member. A host type that only converts to `std::string` no longer compiles as the argument: pass `std::string(value)` instead. The hashed bytes are unchanged.
- A page of the native command journal that does not read back from its scratch file as it was written now fails the read with `report_sink_failed` (reason `scratch_io`) instead of being decoded. Before, a page that read back as zeros was decoded as events with ordinal 0 and no definition, so `native_events(after)` could return fewer command rows than the journal held, with no error; a partly overwritten page, or one whose page record no longer described it, was decoded the same way. Each page now ends with an 8-byte seal over its record and its events, written when the page is spilled and checked every time the page is loaded, before any event is decoded; an event lookup by ordinal and the retirement of acknowledged events load pages through the same check. A page that reads back intact gives the same events as before. A page takes 8 more bytes in its scratch file (an event larger than 32,768 bytes takes 8 more for each transfer it spans), and a journal that has prepared to spill holds 163,880 bytes of page buffers where it held 163,840 (#982).
- `scripts/run_strategy.py` now honors JSON `true` and `false` for Pine boolean
  inputs in `inputs.json`. Previously, it silently used the strategy's default
  for those inputs (#920).
- When the final sync of a report sink file fails, the engine now removes the completion trailer if it can truncate the file. The run still reports the sync error and leaves the receipt incomplete (#921).
- Reading `strategy.avg_trade_percent`, `strategy.avg_winning_trade_percent`
  or `strategy.avg_losing_trade_percent` no longer scans closed trades. The
  cost of a read no longer grows with the trade count, with or without a
  report sink. The averages use the same values and rounding as before (#930).
- `scripts/run_strategy.py` keeps CSV timestamps as exact integer
  milliseconds and reports the file and line for timestamps written with
  a decimal point or exponent, with or without NumPy (#932).
- Moved shipped changes out of Unreleased and restored the missing release
  sections for 1.10.0 through 1.14.0 (#934).
- A large event in the native command journal no longer blocks later orders.
  For example, an accepted order with a 40,000-byte comment can now move to
  scratch and be read back in full when the journal passes 2,048 events (#937).
- The admission journal now reports an I/O error when it cannot read a field's
  type tag. Previously it could report a valid record as corrupt (#939).
- The engine now reports a corrupt exit scratch record if it contains fill
  details for an order that was not placed during a fill, or a bar or time for
  an order with no recorded origin. Previously it silently discarded those
  fields when reading the record (#940).
- Admission and native journal readers now keep the read error when a read
  fails partway through an integer value. They could previously mistake the
  incomplete value for a corrupt record (#941).
- The native C++ journal now rejects an event that omits a required request
  definition. Import returns `corrupt` without storing the event, and reading
  the record directly returns `corrupt` too. Previously, looking up the request
  for such an event could crash the process (#942).
- Saving an exit request in scratch now preserves which openings it can close
  when a C++ caller supplies the list separately. Previously, restoring the
  request on its own or as part of a pending order lost the entire list (#943).
- The Pine adapter now includes every selected opening in its state hash when
  a queued order gets its opening list from an external reader. Previously,
  any such list hashed like an empty one. The adapter currently builds these
  lists inline for Pine strategies. (#945)
- Baseline promotion no longer saves the tooling checkout's App token and installs dependencies before authenticating to GCP. Manual re-runs verify the supplied merge details against GitHub, and promotion requires both the latest verify and parity statuses on the engine PR head (#955).
- A trusted caller can set `PINEFORGE_STRATEGY_SO_SHA256` to check the compiled
  strategy library before it loads. If the digest differs, the JSON harness
  returns a typed error before any constructor in the strategy library runs
  (#956).
- When CMake downloads Eigen 3.4.0 because no suitable system installation is available, it now rejects an archive whose SHA-256 does not match the pinned value (#959).
- Backtests that read and update a Pine map on every bar no longer force its
  scratch file to disk and discard cached pages every 64 KiB. The operating
  system can keep frequently used map pages in memory for the run (#962).
- When a C++ caller appends an encoded command, the admission journal now
  checks the fill that caused the order. If that fill's fields fail the
  reader's checks (for example, the first fill number is zero), append
  returns `corrupt` without storing the record or consuming its sequence
  (#968).
- The C++ admission journal now refuses to store a book row whose draft has
  an invalid command observation, review or sizing receipt. Previously a row
  whose review named another command or had no command could enter the
  journal and make its events unreadable. An empty draft is still valid (#969).
- The C++ admission journal now rejects a record on append or decode if an
  order birth unrelated to a fill carries fill details, or if an unattributed
  birth carries a bar or timestamp other than its defaults. Previously, the
  decoded event silently lost those values. An absent cursor price must match
  the factory's quiet NaN bit for bit (#971).
- The native and admission C++ journals now check the record they are about
  to commit. If that record fails validation or carries a different admission
  sequence, the append leaves the journal unchanged. If the bytes change
  between reads, the native ordinal and admission rejection bar now reflect
  the event actually stored (#972).
- When C++ code calls `WorkingRequestCore` directly, submitting or replacing a request with an unknown command surface, or submitting one with an unknown origin, now throws `std::invalid_argument` before the command is recorded. Only a request from the margin model can produce a margin-call receipt (#974).
- A native C++ host can now submit or replace a close that supplies its list
  of openings through a readback. Live openings in the requested cycle are
  accepted, and the close fills against the same lots as an inline list (#975).
- Restoring a saved exit placement, request or pending order now reports a corrupt scratch record when an enum field contains an unknown value. For example, order family 9 used to be returned even though the last family is 8 (#977).
- Restoring an exit from scratch storage now reports a damaged record if its
  activation bounds or placement evidence are invalid. Previously, a C++
  caller could read back an exit bound to position cycle zero or with a
  direction of zero (#978).
- Restoring an exit placement or pending order now rejects damaged scratch
  records whose reservation or market admission details could never have been
  set. For example, a reservation cannot name owner zero, and a review must
  name the original command and come after it (#979).
- The C++ source adapter now rejects a damaged saved placement or pending order
  if its exit leg's target and current definition name different incarnations,
  or if the target owner is negative (#980).
- When a request stores its opening handles outside the inline list, the Pine adapter now counts them and keeps the placement rows and origins the request still needs. The native C working-order query now reports how many openings the request names and the first handle in kernel order. Previously these readers saw an empty list. Stock Pine and C submissions build inline lists (#981).
- Backtests now stop and name the input when they read a malformed numeric or
  boolean override. For example, `abc` no longer falls back to the script
  default, and `12abc` or `12.5` is no longer read as the integer `12` (#918).
- `scripts/run_strategy.py` now honors JSON `true` and `false` in
  `strategy_overrides` in `inputs.json`. Before, `true` was read as false
  for settings such as `process_orders_on_close` and `calc_on_order_fills` (#922).
- Series-length `ta.sma`, `ta.highest`, `ta.lowest`, `ta.highestbars`,
  `ta.lowestbars` and `ta.percentile_nearest_rank` can use more than 15,000 bars
  of lookback. The default has no cap. Set `--limit-ta-lookback N` to cap the
  lookback at N bars, or use `--tv-compat` for the 15,000-bar cap. An explicit
  `0` overrides that cap. Without a cap these call sites keep their full
  history (#931).
- The live engine layout stamp advances from 5 to 12: the consumer retains
  the strategy's lookback setting, and later changes in this release move the
  layout again, most recently the limit penetration policy (#1220) and the
  per-window intraday grids (#1221). Rebuild live strategy modules against the
  matching engine headers. `pf_native_run_spec_v1` grows, so `PF_ABI_VERSION` rises from 5 to 6 (#1161).
- Disclosed: 1.12.0, like 1.13.0, changed the internal layout that
  `pineforge-live` reads while keeping `PF_STREAM_ENGINE_LAYOUT_VERSION` at 4.
  A 1.12.x `pineforge-live` therefore did not refuse a module built against
  1.11.x headers, and a 1.13.x one did not refuse a 1.11.x or 1.12.x module.
  The ABI stability page now names both releases. Build each strategy module
  against the headers and archive of the release whose `pineforge-live` loads
  it. (#1042)
### State hashes
- A positive series-length TA lookback cap is included in the continuation
  hash. The unlimited setting adds no field to the hash.
- Runs with bounded scratch tables no longer stop at 4,096 active order IDs
  by default. A host can set a different limit with
  `strategy_set_scratch_live_order_ids_limit_v1`, or with
  `--limit-live-order-ids` in the jailed JSON runner. The limits on the
  total distinct order IDs and their stored bytes still apply, and a positive
  limit is part of a bounded run's continuation hash (#936).
- The native order journal and the market admission journal now refuse imported
  records that use undeclared enum values. An unknown group effect could
  previously cancel a live sibling order even though nothing filled. Reading
  such a record, or folding one into the admission digest, now reports `corrupt`
  (#944).
- A host-supplied exchange rate no longer changes profit when a Pine strategy's
  account uses the chart's quote currency. Buying one unit at 100 and selling
  it at 104 now earns 4 USDT in a USDT account, even with a rate of 1.25.
  This also applies when `currency` is omitted or set to `currency.NONE` (#954).
- The container checks a private copy of mounted `strategy.cpp` against the
  same generated C++ rules used during Pine translation before compiling it.
  Files that fail the check get a `run_request_invalid` error. A matching host
  digest is still required unless the caller uses the local vouch opt-out (#958).
- The run-failure catalog now lists four missing messages for rejected
  intrabar paths, covering lower data source failures and bar magnifier
  calendar, timestamp, and path count failures (#960).
- A raw append to a native request journal now returns `ScratchStatus::corrupt`
  without changing the journal if a request definition belongs to another run,
  even when its event ordinal is newer (#967).
- The admission journal now rejects a fill record whose cursor position is neither
  `Point` nor `Segment`. Previously, it could read an invalid position as `Segment`
  but hash the stored number, giving the same event two different digests (#970).
- Reading a saved exit placement or pending order with an invalid birth cursor
  or fill evaluation now throws `ExitScratchError` with status `corrupt`.
  C++ callers no longer need a separate `std::invalid_argument` handler for
  these damaged records (#973).
- The native continuation hash and sibling claims now use the openings a close is bound to, including when the order core stores the list externally. The same list contributes the same hash in either form, and a sibling in the same cycle shares the claim only if its list matches. An unreadable list reports an error. Inline hashes keep their previous values (#976).
- On the session `0930-1200,1300-1600`, intraday bars built from a lower timeframe now open where TradingView opens them. Since 0.13.0 the engine counted this session's bars from its 09:30 open, so 60-minute bars opened at 09:30, 10:30 and so on to 15:30, and 240-minute bars at 09:30 and 13:30: a 60-minute bar opened inside the lunch break, and the 240-minute bar ran across it. The session's bars are now counted from 09:00, and the day's first bar opens at 09:30. This changes charts aggregated from a lower timeframe, `request.security`, `time()`, `time_close()` and `timeframe.change()` on this session, and the bar magnifier's intrabars there, for every bar width that does not divide 30 minutes. Widths of 1, 2, 3, 5, 6, 10, 15 and 30 minutes, and every other session, are unchanged. A native host that supplies this session's bars at a changed width must label them on the new opens. The live runner still refuses 45-, 60- and 120-minute charts of this session in bars mode. (#983)
- An intraday bar that holds trading on both sides of a session break is now completed once, with everything that traded in it. A higher-timeframe `request.security` series and a native host's timeframe subscription used to complete such a bar at the break, and what traded in it after the reopen was then in no completed bar: on the session `0900-1130,1230-1530` the 240-minute bar that opens at 09:00 held nothing from 12:30 to 13:00, on `1900-0745,0830-1320` the one that opens at 07:00 held nothing from 08:30 to 11:00, and on `0930-1200,1300-1600`, before the change above, the 240-minute bar that opens at 09:30 held nothing from 13:00 to 13:30. On a chart of such bars built from a lower timeframe, the same early completion also kept lower-timeframe bars out of `request.security`: on `0900-1130,1230-1530` at 240 minutes a daily request never received the 12:30 bar. Such a bar now ends where `time_close()` already put it (13:00 and 11:00 in the first two examples), so on a day that trades after the break it is completed after the reopen, later than before. Half-day timing is unchanged: when nothing trades in the bar after the break and the engine holds the next input bar (a backtest, or a stream's warmup), the bar is still completed at the break, and a request's values arrive on the same chart bar as before. Where the next bar is not known (a stream's live bars, the last bar of a run, or a `feed()` call that does not pass it), such a bar is not completed at the break: it waits for the next bar. A bar whose own end is at or before the reopen is still completed at the break. (#983)
- When a partial percentage exit waits for a named market entry's fill to set its price and has a place in the exit queue, its share uses the quantity that entry actually opens, long or short. On a one-contract quantity step, two waiting 50% exits on a three-contract entry reserve one contract each, leaving one for a later full stop. If the sole market entry fills from flat at the signal close without recalculation on fills, and only the newly sized partials would delay the bracket, an untriggered stop already resting for that entry remains eligible on the next bar (#810).

## 1.14.0 — 2026-11-20

[Full 1.14.0 release notes](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.14.0)

### Changed

- When a partial `strategy.exit(qty = ...)` is reissued before a full exit for the same entry, it can now fill for its specified quantity at its own price, leaving only the remainder for the full exit; previously, the full exit could close the entire entry in one trade. Exits sized with a `qty_percent` below 100, and partial exits that are not followed by a full exit, are unchanged (#810).
- The engine layout stamp that `pineforge-live` checks, `PF_STREAM_ENGINE_LAYOUT_VERSION`, is now 5. A strategy module built against 1.13.x headers declares stamp 4 and is refused by a 1.14.0 `pineforge-live` before it is created (`strategy engine layout mismatch: module=4 runtime=5`): rebuild such modules against the matching 1.14.0 headers. The earlier miss, disclosed: 1.13.0 changed the same internal layout without raising the stamp, so a module built against 1.12.x headers and loaded into a 1.13.x `pineforge-live` was not refused; rebuild such modules against matching headers too. `PF_ABI_VERSION` stays 5, and the C API and its caller-allocated structures are unchanged.
- A new host helper, `strategy_convert_identity_or_warn`, lets generated code report `strategy.convert_to_account` and `strategy.convert_to_symbol` calls that had no account-currency rate: the value still comes back unchanged, and the run's warnings now list `currency_conversion_rate_unavailable` once for each such call site (#376).

### Native live report storage

- The native live runner can now keep its report's equity curve and settled report rows out of memory, so that its memory does not grow with the number of inputs it has processed. Pass `--native-event-retention window` to keep memory bounded. Without that option a module configured with `--native-config` keeps the whole event record its configuration declares, as in 1.13.0, and the runner's memory still grows with the inputs. `window` keeps only the unread window of that record; what it trades is described under the option below. With `window` the engine's per-bar equity curve and the curve of the exact ratios also leave the process, through an anonymous scratch file beside the ledger (24 bytes per report point, not counted by `--max-ledger-bytes`), and once the stream is realtime the engine releases its curve points as the report takes them, keeping only the newest; a release before the stream is realtime is refused with an internal error, and a whole-report read puts the released points back in front of the engine's curve before it reads. This is the `window` contract for that file: a failed write to it ends the run with exit status 1 before the input commits, and a restart replays the ledger; a write past the per-file size limit (`ulimit -f`) ends the process with SIGXFSZ unless the process ignores that signal. A ledger on a memory filesystem keeps the curve in memory under `window`, with a second warning on stderr. A default run keeps the curve in memory as 1.13.0 did. `commands` keeps the whole command journal and every account row, and `full` keeps every event; both grow with the inputs. Some state still grows under `window`: the engine's closed trades (older rows in its scratch files behind a fixed cache) and, with broker-state hash recording on, one 8-byte hash per script bar. The time of one input is still linear in its cursor for the default stream, because each cumulative line repeats every row so far and the default exact ratios walk the whole curve.
- What changes by default, with no option, for a module with the matching engine-layout stamp, and what stays identical. In every mode the cumulative report document keeps only its scalar members and the rows of the newest input in the process: settled trade, curve and hash rows go to anonymous files beside the ledger, and each `--report-jsonl` line is written to stdout from those files instead of being rebuilt from a retained document, and a report checkpoint is folded through the same files. The curve for the exact ratios and the engine's own per-bar curve stay in memory by default, as in 1.13.0; only `--native-event-retention window` moves them out (see the first bullet). Report lines, ledger rows, checkpoint payload bytes and exports are byte-identical. In detail: (a) the runner creates anonymous spool files in the ledger's directory (opened with `O_TMPFILE`, or created and unlinked at once where that is not available), so they never show in the directory and are released when the runner exits; when that directory cannot hold such a file the runner prints a warning and keeps the settled rows in memory, as 1.13.0 did. The runner needs free disk beside the ledger for these files, about the size of one cumulative report, and `--max-ledger-bytes` does not count them. When a write to a spool file returns an error (a full disk, an exceeded quota, an I/O error), or would take the file past the process's per-file size limit (`ulimit -f`, RLIMIT_FSIZE; read before the write, so a spool never raises SIGXFSZ), the run does not stop: it prints one warning naming the cause, keeps the rows it could not write, and every later settled row, in memory, as 1.13.0 did, and goes on with the same bytes; from then on its memory grows with the inputs as in 1.13.0, in every mode, `--native-event-retention window` included. A read error of a spool file (the files the cumulative `--report-jsonl` lines are written from) is not covered and cannot fall back, since the bytes are only in the file: it ends the run with exit status 1 after the input is durable, and a restart replays the ledger (1.13.0 read no such files). The ledger is not covered by this: a write of it past such a limit ends the process with SIGXFSZ unless the process ignores that signal (the ledger's does so in 1.13.0). (b) A default run keeps the engine's own per-bar equity curve in memory as 1.13.0 did and creates no curve scratch file; the curve a run exports and every report byte are identical (a test pins a default run's equity export to the 1.13.0 build's). (c) A ledger directory on a memory filesystem prints a warning on stderr that the settled rows stay in memory. (d) A report checkpoint above cursor 512 is folded through spool files in the ledger's directory; where no such file can be created or written there, the fold keeps those rows in memory (with the one warning above) and the checkpoint is written as before. (e) A report checkpoint above cursor 512 now reads every report row from cursor 0, where 1.13.0 started from the nearest earlier checkpoint. Checkpoints sit at K, 2K, 4K, ... (K is `--checkpoint-interval`, 1024 by default, so every one is above 512), and the checkpoints up to 2^m·K read about K + 2K + ... + 2^m·K = (2^(m+1) − 1)·K rows in all, less than twice the cursor of the last one, where 1.13.0 read about that cursor once (2^m·K). The read no longer goes through the nearest earlier checkpoint, so that checkpoint's own verification (its payload hash and integrity digests) is no longer repeated by it; the bytes written are the same. The read runs inside the boundary input's own transaction, so that input's commit takes as long as the read. The BLOB checkpoint storage is not among these: it applies only with `--native-event-retention window`.
- What is stored or written differently. With `--native-event-retention window`, a checkpoint payload above 1 MiB is also written into its row in pieces and stored as a BLOB, with the same bytes; under `--max-ledger-bytes` such a checkpoint is admitted whole before its first write and then written with SQLite's page spilling on, so it no longer waits in memory for its commit. Without that option the payload is built as one string and stored as TEXT, as in 1.13.0. The ledger's schema is unchanged: its `payload` column is declared TEXT and SQLite keeps each value's own type, so a ledger written with `window` can hold a BLOB payload for a large row, which `CAST(payload AS TEXT)` reads as text; a ledger of a run without the option has the 1.13.0 form; as before, export does not read a payload of that size. The spool files of the default (above) and the extra report rows a checkpoint above cursor 512 reads are the other differences in what the runner writes and reads.
- Documentation: runner/README.md described a work deadline for the memory row and sizes it omitted, which the row at 1.13.0 no longer had (its sizes were 1,000, 10,000 and 100,000 inputs, every one run); it now describes the row as it is.
- `--native-event-retention window|commands|full` is a new opt-in runner option (with `--native-config` only); without it nothing changes from 1.13.0 in what a native host reads from `native_events()`. `window` is what bounds memory, and what it trades: a host that polls `native_events()` without acknowledging no longer reads the whole run. Command events a host has not acknowledged are retired at each script bar when it has never acknowledged (acknowledging from its run begin, `native_acknowledge_events(0)`, keeps every unread command), and no driver point or account row is kept, acknowledged or not. `commands` keeps the whole command journal and every account row; `full` keeps every event of the run. The run spec, its digest, every state hash and every report byte are the same under each choice. `NativeStrategyHost::native_events_dropped(kind)` and the new C export `strategy_native_events_dropped_v1` count, per kind, every event a narrower retention let go unread; every existing export, `strategy_native_margin_call_v1` included, answers as before.

### Higher timeframe security feeds

- A `request.security()` call on a fixed timeframe that is not a multiple of the chart's, such as `"75"` on a 60-minute chart, now uses the bars the host supplied for that timeframe when they are present: each requested bar completes at its own close, clipped by the session, and is published on the chart bar that close belongs to. Before (engine 1.9.1 to 1.13.0), such a request was served from the chart's own bars, so a script that sized its entries from the requested close booked the wrong quantities. Requests the chart divides, calendar timeframes and requests without supplied bars keep their behaviour (#718).
- When the host supplies bars for such a request and one of them is not on the requested timeframe's grid, the run is refused with run-failure code `security_feed_refused`, reason `native_feed_grid`, the requested timeframe as an argument and the message `native fixed-period bar is off the requested grid` (#718).
- If a host adds, replaces or removes a native security feed with `set_native_security_feed` while a run is in progress, a run that reads a native security feed through `request.security()` with `lookahead = barmerge.lookahead_on` on a fixed timeframe higher than the chart's and not a multiple of it now stops with the error `native security feeds changed during the run` at its next read of those bars (#718).

## 1.13.0 — 2026-11-18

[Full 1.13.0 release notes](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.13.0)

### Changed

- N-day (count>1) Day period keys now restart on 1 January, matching TradingView and the interval bounds.
- The engine adds the account-currency scalar rate setter and the
  `currency_conversion_rate_unavailable` failure code for conversions that
  have no supplied rate.

## 1.12.0

[Full 1.12.0 release notes](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.12.0)

### Changed

- An invalid timezone name can now stop a run with `pine_timezone_error`
  instead of falling back to UTC.

## 1.11.0

[Full 1.11.0 release notes](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.11.0)

### Changed

- **Strategy modules built against 1.10.x must be rebuilt.** The C++ script
  ABI epoch moves from `engine_script_run_v19` to `engine_script_run_v20`
  (and `PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V19` to `..._V20`) because
  `PF_STREAM_ENGINE_LAYOUT_VERSION` moves from 3 to 4 and the layout of
  `CacheDefaults` changed. This is an explicit exception to the earlier
  promise of one epoch throughout 1.x, and the existing engine and codegen
  pairing rule applies. The C API only gains functions; the caller-allocated
  C report and trade layouts are unchanged, and the state-hash domain tags
  keep their names.
- The run-failure catalog adds typed failures for history budgets, map
  capacity and selected-window capacity limits.

## 1.10.0

[Full 1.10.0 release notes](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.10.0)

- The Linux x86_64 prebuilt archive uses glibc 2.38 symbols. Strategy modules
  use stream layout stamp 3 and the `engine_script_run_v19` ABI epoch.

## Notes collected through 1.14.0

The following notes were accumulated under Unreleased without recording which
version shipped each change. See the release notes linked above for the list
of changes in each tag.

- On a chart aggregated from a lower timeframe, an order that a fill places or replaces at the bar's open now starts working at that fill, as it does on the plain chart: for example the exits of an entry that fills there, or the exits a pyramiding add re-arms. Before, such an order started at the bar's close, so an exit that the same bar crosses after its open could fill on a later bar or point, and the trade's drawdown and run-up could differ from the plain chart's. This affects confirmed runs on aggregated charts whose entries or adds place or replace orders when they fill; plain charts and every other path are unchanged.

- The engine gains the checked source adapters `pineforge::source::PineEma`, `PineTsi`, `PineMacd`, `PineKc` and `PineKcw` in `pineforge/source/pine_ta_length.hpp`. They stop a run with TradingView's error for an `na`, zero or negative length at the call's first execution, never at construction, and compute the values of `ta::EMA`, `ta::TSI`, `ta::MACD`, `ta::KC` and `ta::KCW` for a valid length. Code generated by the released code generator does not reference the new types. This is the engine half of [pineforge-codegen-oss #291](https://github.com/pineforge-4pass/pineforge-codegen-oss/issues/291); the code generator change that uses these types follows in a later release.
- `ta::KC` and `ta::KCW` now refuse an `na` or non-positive length and a non-positive multiplier when they are constructed, with run-failure code `pine_invalid_argument` and an error that names the argument and the function, for example "Invalid value of the 'mult' argument (0) in the 'kc' function. It must be > 0." Code from the released code generator that constructs these classes with such arguments now stops at that point instead of computing values (pineforge-codegen-oss #291).
- With the default first-in-first-out close rule, when a market add reuses an entry ID and the script calls that ID's `strategy.exit` orders again with explicit quantities (`qty`) in the same calculation, a stop that the add's bar crosses now gives one trade row for each exit order, as TradingView's list does. The older entry's orders fill first, then the add's own in the order the script called them, each for its own quantity and from the oldest open lot. Before, the add's whole lot was closed in one row under the ID of the first order that filled, and the add's own orders ended unfilled. The rows follow TradingView's trade lists of the scripts that exercise this case, without `process_orders_on_close`; in them the bar, the price and the total quantity are unchanged, and each row carries its own order's exit ID, quantity and commission (a commission charged per order is charged for each of them). Exits under `close_entries_rule = "ANY"`, exits sized with `qty_percent`, exits without `from_entry` and scripts with `calc_on_order_fills` are unchanged (#901).
- `ta.ema` now steps as `ema[1] + alpha * (src - ema[1])`, and `ta.sma` and `math.sum` now read the exact sum of their window, rounded once, so an all-zero window reads 0 and `ta.sma` over equal values reads that value, up to its last bit. Both follow TradingView's exact values captured on 2026-11-16 and 2026-11-17 and replace the sliding sum of September 2026. Biased `ta.stdev` is built on the same window sums and changes with them; it has not been measured against TradingView again (#731).
- `ta.rma` now seeds with the exact sum of its first window, rounded once, the value `ta.sma` gives; the recursion after the seed is unchanged. It follows TradingView's exact values captured on 2026-11-18 for `ta.rma(close, 3)` on BINANCE:ETHUSDT.P 15m, where the running sum it replaces was one unit in the last place off on some windows. `ta.rsi`, `ta.atr`, `ta.dmi` and what is built on them seed through `ta.rma`, so their first values and what follows can differ in the last bit (#731).
- The live runner now admits confirmed count-1 daily and weekly charts on daylight-saving calendars; other counts and tick/clock delivery on those calendars remain refused (#819).
- Checkpoints for `ta.sma`, biased `ta.stdev`, `ta.bb`, `math.sum` and `ta.change` now copy contiguous owning window buffers and reuse them on restore, preserving the arithmetic and rewind rules (#809).
- The JSON harness and live runner now forward the symbol's quantity-step metadata for default `strategy.entry(..., qty=na)` sizing (#716 item 1).
- The same quantity-step metadata is now forwarded for explicit `strategy.entry(..., qty=...)` quantities (#716 item 2).
- Explicit `strategy.order()` quantities now floor executable units at declared decimal quantity steps while preserving the source quantity; the boundary control is not measured against TradingView (#716 item 2).
- `strategy.order()` now carries its comment, TradingView's eighth argument: it is the signal text of the order's fills in the trade list, on the entry row of a trade the order opens and on the exit row of a trade it closes, and a comment that is not valid UTF-8 is refused like the comment of every other order command. The seven-argument call is unchanged and is the call with an empty comment.
- The prebuilt Linux archives need glibc 2.35 or newer (for example Ubuntu 22.04 or Debian 12 and later), and the release check now refuses an archive that needs a newer glibc.
- Multi-day charts restart their trading-date grid each year; measured on 24x7 daily input for chart bars, last_bar_index, barstate.islast and the open-trade report row. Streams and live charts use the same year-restart grid as chart history: an N-day bar opens on 1 January, and the last bar of a year is shorter when the year's day count is not a multiple of N. Selected windows on generated N-day chart partitions are refused. Time offsets, exchange calendars and intraday input are not measured against TradingView.
  For a live or realtime chart this follows TradingView's chart-history rule; it has not been measured against TradingView realtime bars. It is a behaviour change from 1.12 for live N-day charts (`2D`, `3D` and so on), whose bars 1.12 counted in whole N-day steps from 1970-01-01: warmup and feed bars must now be labelled on the year-restart grid, and a bar labelled on the 1.12 grid is refused wherever the two grids differ. At startup the live runner admits the year's short last bar only when the next bar opens on 1 January, and still refuses a multi-day chart with any other gap or overlap.
- `str.match` no longer reports "no match" after a memory failure; the failure now reaches `out_of_memory`.
  A pattern over the limits of the engine's regular-expression library stops the run with `pine_string_error` and reason `regex_resource_limit`, which is not retryable.
  An invalid regular expression now stops the run with a typed error, as TradingView does; it used to return an empty string. The message is TradingView's text with the engine's bar prefix, `Error on bar N: `, or `Error before the first bar: ` when no bar is being executed.
  Patterns the engine's regular-expression library does not support also stop the run now, with the same error. On the Linux build these include lookbehind, named groups, inline flags such as `(?i)`, comment groups, atomic groups, conditionals, `\p{...}` classes and `{,n}` repeats; lookahead, lazy quantifiers, back-references, POSIX classes and `\b` are accepted.
- A memory failure during a session-calendar lookup now fails the run with a typed error instead of reading the bar as out of session.
- A failed `setenv` or a memory failure during a timezone switch now fails the run instead of continuing in the previous zone or in UTC.
- When the engine switches the process time zone to use a symbol, chart, or script-specified zone, it now restores the previous setting afterward. If restoring fails, the error is written to standard error, the run continues, and the process keeps the switched time zone. The switch, the restore and every environment variable the engine itself reads (`TZDIR`, `TMPDIR` and the engine's own settings) now take one lock, so an engine thread no longer reads the process environment while another engine thread is switching or restoring the time zone. Inside a batch run, and inside each call of a streaming session, the restore is left to the end of the call: until the call returns the process keeps the zone the engine last used, which other code in the process sees, so a run in one zone switches once and restores once. If the caller sets `TZ` during the call to anything but the zone the engine has in force, that value is the one the process ends with. An engine function called outside a run restores before it returns, and a session calendar asked outside a run switches and restores once per session day. With runs on several threads at once, one of them at a time holds the restore, and the others restore after each use while they need a different zone; once all of them have returned, the process has the caller's setting. Where the caller's `TZ` or the zone is 256 bytes or longer, the engine restores after each use. That lock belongs to one engine image: code outside the engine that reads or writes the environment on another thread, and a second separately linked engine image in the same process, are not covered by it, and two images that run at the same time can leave the process in a zone one of them used (#899).
- A timezone database lookup that fails because no file descriptors or memory are available, an input/output error occurs, or the database is missing now fails the run with an engine error instead of reporting an incorrect timezone name.
- A timezone name written in a script that the engine's own calendar functions do not accept now raises `pine_timezone_error` with the function and zone instead of silently reading UTC. Paired codegen 1.13.0 also makes calendar-form `timestamp()` stop at its first evaluation when the engine rejects a zone name, fixing the silent UTC fallback affecting codegen 1.12.0 ([pineforge-codegen-oss #384](https://github.com/pineforge-4pass/pineforge-codegen-oss/issues/384)); regenerate and relink affected strategies. This addition to the public failure catalog requires a minor release. The message is TradingView's text with the engine's bar prefix, `Error on bar N: `, or `Error before the first bar: ` when no bar is being executed, and the arguments carry `bar_index`.
- The void C setters for instrument and run settings now record exceptions on
  the handle, including allocation failures and changes refused by the engine.
  `strategy_last_run_status` reads 1; `strategy_get_last_error` and
  `strategy_get_last_error_code` return the failure text and code.
  The recorded text begins "Error before the first bar: " (or "Error on bar N: "
  when a bar is being executed). A setup failure makes the next run start fail
  once with that record; the following start clears it and starts normally.
  The failed setter did not apply its value, so retrying the start without
  reapplying the setter uses the previous value. The documented refusal of a
  quote write after a selected run has sealed is still dropped silently and
  read through `strategy_state_query_status_v1`.
- Non-positive or NaN `mintick` or `pointvalue` values in `--syminfo`, and
  `path_order` modes outside 0, 1 and 2, now produce typed refusals instead of
  being ignored or reset to AUTO. An invalid `mintick` is refused as `symbol_feeds_refused` with reason
  `syminfo_mintick_invalid`; an invalid point value uses the existing symbol metadata error, `symbol_metadata_rejected` with field `point_value`.
- The JSON harness now honors explicit `qty_step`; both `qty_step` and
  `mincontract` require positive finite JSON numbers. The explicit step takes
  precedence while the minimum retains its own value, and minimum-only inputs
  keep their previous behavior. `pineforge-live` also accepts
  `--syminfo mincontract=...`.
- `strategy_get_run_warnings` exposes one named warning per `request.security` call site whose requested timeframe is not a multiple of its evaluator's feed timeframe; values, trades and run acceptance are unchanged (#718).
- The Docker report and `scripts/run_strategy.py` now show the engine's run warnings as `diagnostics.warnings` when a run has any, and are unchanged otherwise (#718).
- A native run started on a handle that is not ready, because it was never configured or its previous run already completed, is now refused with `native run requires configure_native before each run`, so the message names what to do. The earlier message, `native run requires configure_native`, is the start of the new one, and the run-failure catalog lists both under `engine_invariant`. The refusal itself is unchanged: its code, the handle's state and the retained rows are as before (#718).
- A percent-of-equity default quantity above 100 percent is now capped at 100 percent of equity when `margin_long` and `margin_short` are both 0 (#805).
- `strategy.close(qty = ...)` now floors the quantity to the declared quantity step and closes that much, as TradingView does; a quantity that floors to zero or exceeds the entry id's position closes that whole position. Positive explicit `strategy.exit(qty = ...)` quantities now floor to the declared step; a quantity below one step is ignored unless `qty_percent` is below 100, so with the default `qty_percent = 100` the exit covers the whole position, as TradingView does; with `qty_percent` below 100 such a quantity is kept as given, as before. Measured against TradingView on one instrument and lot (a 0.00001 step, pyramiding 1, the default close rule, one entry id); not measured: `close_entries_rule = "ANY"`, pyramided entry ids, whole-unit steps, lots that are not a power of ten, and a sub-step `strategy.exit` quantity with `qty_percent` below 100 (#716).
- A qualifying full-margin long position now marks and sells margin calls on the chart tick, rounds the requirement from the exact decimal product to ten significant digits but never more coarsely than one currency unit, and re-checks once after a call, carrying any further sale to the next waypoint unless that waypoint makes its own call; the further sale after a re-check is sized at that bar's close; a call at the bar's close is checked after the script's calculation of that bar, like the other checks at that close, and a margin sale earlier in the bar does not skip that close check (#812). Every margin requirement and margin deficit of a margin call, for longs and shorts, is now rounded the same way: ten significant digits, never more coarsely than one currency unit; values below 10^10 are unchanged. A long position qualifies when all of these hold: margin calls are on (the default); the account is unleveraged for longs (`margin_long` exactly 100) with no slippage, no fixed commission (none, or a percentage), a point value and an account currency rate of exactly 1 with no time-stamped rate changes, and no intraday loss, drawdown, consecutive-loss-days or filled-order limit; `pyramiding` is 0 or 1; orders are not processed on close, there is no recalculation on fills and no bar magnifier; the feed is not an observed-tick input, a quantity step is set and lies between zero and one unit and, multiplied by the bar's high, is still below one, and the minimum tick is finite and positive; the position is one long lot opened at a bar's open by an order with no limit or stop price and not placed by `strategy.order`; and no pending bracket leg, pending relative exit, live opening order or live limit-exit, stop-exit or trailing-exit order exists. A whole-position close placed on an earlier bar and still pending at the open runs before any call. Every other position keeps its previous margin-call behavior, apart from that rounding above 10^10.
- With `process_orders_on_close` and the default FIFO close rule, the named `strategy.exit` calls of a reversing `strategy.entry` with an explicit quantity, placed in the same execution after a `strategy.close` of the old position, are now sized from the new entry's own quantity: a percentage exit takes its share of the new entry and an absolute-quantity exit keeps its quantity, instead of being sized from a basis reduced by the old position (#803).
- Without `process_orders_on_close`, the named `strategy.exit` calls placed with a reversing `strategy.entry` of explicit quantity now take their percentage from the new entry when its size differs from the position it replaces, and a take-profit given as an absolute quantity now fires; before, the percentage was taken from the position being replaced and an absolute-quantity take-profit never fired (#803).
- `strategy.risk.max_drawdown` is now tested at the order fills that close units, on the equity at that fill with open positions included, against the highest equity at such fills (the equity at an opening fill or at a bar close does not raise it), and a breach closes every open position at that fill's price (exit text "Close Position (Max Drawdown)"), cancels the pending orders and blocks later entries; before, it was measured once per bar close and only refused new entries (#804).
- A run refused because its input, script or intrabar timeframes do not fit now names the timeframes and the rule instead of an internal field number, and its structured error args carry the timeframes and reason (#813).
- The internal native Store live-object policy defaults to 0 (unbounded).
  The former capped default of 1,048,576 is now 0. Native limits are kept
  exactly: every positive uint64, including UINT64_MAX, is finite;
  signed negative input is refused before conversion. Finite cohort refusals
  keep `scratch_capacity_exceeded` and `resource=cohort`, but omit the
  "approved maximum" text. Physical backing failures remain separate.
  Only native embedders and tests set this parameter; there is no CLI,
  environment or JSON ingress. Strategies must be recompiled with the new
  headers to receive the unbounded default. Shape layout is unchanged, with
  no native layout stamp change: an old plugin's explicit 1,048,576 remains
  finite on a new engine; a new plugin's 0 selects the former default on an
  old engine.
- `ta.percentile_nearest_rank` now accepts a series length at runtime. Each
  call site retains its own appended source history and computes the
  nearest-rank percentile over the requested recent values, within the
  documented historical limit.
- `ta.pvt` and `ta.obv` now have no value (`na`) on the first bar of their
  series, as on TradingView, where each term needs the previous bar's close;
  they returned 0 on that bar before; every later value is unchanged.
- An exit given in ticks and without `from_entry` that follows a market entry in
  the same execution now takes effect when that entry fills, as a named exit does.
- `pineforge-live` status files now report `metrics.feed_idle_ms`, the
  milliseconds since the last feed arrival, or null before the first; the
  consumer owns freshness. HTTP and WebSocket feeds now also default to no
  idle or message deadline, with 0 meaning none and positive seconds accepted
  when their milliseconds fit a `long`. A caller relying on the former
  15 second network default to end a run must set the timeout flag or close
  the connection. The TCP/TLS connect no longer has a fixed 5000 ms bound:
  the new `--feed-connect-timeout S` (integer seconds, network feeds only)
  defaults to 0, which sets the connect option to the largest value libcurl
  accepts, so the runner adds no connect bound: connecting ends only on a
  system or peer failure, unless a nonzero `--feed-message-timeout` ends it
  sooner (that total timeout covers connecting). A positive value sets the
  connect bound in seconds. Files and stdin ignore a well-formed value;
  malformed values are refused for every feed kind.
- `pineforge-live run --trade-text PATH` optionally writes a separate finished
  report companion with all four trade text fields, run and row identity,
  and a count/SHA-256 trailer. It is off by default and has no text size cap;
  primary report and sink bytes remain unchanged.
- **Default change, user-visible:** `pineforge-live run --feed -` (the stdin
  feed) no longer ends a run by itself after 15 seconds without data or 15
  seconds to complete a line. With neither flag given, `--feed-idle-timeout`
  and `--feed-message-timeout` now default to 0, meaning no limit, so a quiet
  market is not an error; the run ends when stdin closes or the process is
  stopped. A caller that relied on the 15 second default to end a run must
  close stdin or pass an explicit value. A set value still ends intake: for
  stdin the flags accept 0 (no limit) and any positive number of seconds (the
  300 second upper bound is gone); network feeds (`--feed-url`, HTTP and
  WebSocket) and local files keep the default of 15 and the 1 to 300 range, and
  refuse 0 with a message naming the flag. The stdin idle clock no longer counts
  the engine's own processing time: a long consume pass (a sanitizer build, a
  slow report consumer) is not idle, and a partial line is measured from its
  first byte or from the end of the pass that precedes it, so a sender that
  dribbles bytes cannot keep an unfinished line alive past a set message
  timeout.
- **Validation grading ([#664]).** Strategies whose `strategy.exit` uses a
  `trail_points`, `trail_offset` or `trail_price` parameter now use the
  production profile with the existing count and entry limits, a 0.02% exit
  limit and a 1% P&L limit. The exit-coupled P&L forgiveness window narrows
  with that exit limit from 0.05% to 0.02% for trail_* probes. The exit and
  P&L gates remain per-strategy 90th-percentile measurements.
- Full and transpile-only runs with `PINEFORGE_WORK_DIR` set are refused with exit status 4.
- A `strategy.exit` on a short position whose `limit` computes to a negative number now keeps its order resting, so the exit reserves its `qty_percent` share and a later partial exit for the same entry closes the share left after that reservation; before, the exit placed no order and reserved nothing, and the later exit took its full percentage of the open position. The resting order has a zero trigger: it never fills at a positive price, and a feed with prices at or below zero would fill it at 0, where TradingView's order at a limit of, say, -20 would not (#826).

- The container entrypoint accepts `PINEFORGE_BUILD_ONLY=1` with an empty
  caller-owned `PINEFORGE_WORK_DIR`, retaining the compiled artifacts and an
  `engine-step.json` manifest for a separate engine invocation. The manifest
  records the exact arguments, working directory, artifact hashes,
  inherited-descriptor contract and structured status mapping distinguishing
  engine exits from build-phase failures; the two-phase run documentation
  describes the caller's integrity checks and read-only execution boundary.
- An opt-in supervised report channel separates report and diagnostic output
  and records terminal delivery facts. It is not yet host-attested and needs
  an external sink for now, while the internal snapshot handoff is pending.
  Unset or zero report, diagnostic, wall and stall limits are unlimited;
  positive values apply exactly, subject to any positive host grant.
- the supervised report channel does not forward the host run-quota marker; it refuses to start when a PF_RUN_QUOTA_ variable is set.
- The supervised channel's `--post-exit-drain-ms`
  (`PINEFORGE_CHANNEL_POST_EXIT_DRAIN_MS`) controls how long diagnostic and
  receipt pipes may stay open after their owners exit. The default is 1000 ms;
  zero waits without a drain deadline. This guards against a leaked descendant
  that outlives its parent and keeps an output pipe open. Progress does not
  renew the grace; expiry names the parameter in terminal diagnostics.
  `--stop-grace-ms` (`PINEFORGE_CHANNEL_STOP_GRACE_MS`) controls the separate
  TERM-to-KILL cleanup grace, with the same 1000 ms default and zero meaning
  unlimited. For both grace parameters, operator 0 means unlimited; an absent
  operator value takes the 1000 ms default; an absent or zero host grant means
  no host limit, so that default still applies when the operator gave no value;
  a positive host grant makes an absent operator value take the grant, refuses
  a positive operator value above it, and refuses operator 0 as exceeding it.
  Terminal records carry a `diagnostics` list of text strings, each cut at
  1,024 bytes; a jailed refusal names its parameter there.
- Sink validation preserves the effective producer profile in an explicit
  environment. Under the jailed profile it uses provisional binary stdout,
  with no sink spool or file, and buffers at most the planned sink bound in
  memory. `--planned-sink-bytes` (`PINEFORGE_REPORT_PLANNED_SINK_BYTES`) or
  attested `planned_sink_bytes` supplies that bound; unset or zero uses a
  positive report allowance when available, otherwise admission refuses before
  launching the producer. On a jailed profile the arena is fixed, so an
  unlimited sink has no meaning there. Publication requires exit 0, a complete
  receipt, and independent byte-count and hash agreement. Unjailed validation
  keeps file mode and an unlimited report allowance supplies no finalizer cap.
- Container compile guards are opt-in and off when all three settings are
  unset. Once opted in, an unset or zero value is unlimited and a positive
  value is exact; when no dimension is limited, the original compile and
  binding behavior is retained.
- The runner no longer refuses more than 256 symbols or total extra feeds in a
  `--symbol-feeds` index, and the two request-feed inventory readers (the
  runner's and `bind_compiled_inventory.py`) no longer refuse an inventory over
  8 MiB: both limits are now parameters whose default is no limit.
  `--max-symbol-feeds N` and `--max-inventory-bytes N` (environment
  `PINEFORGE_MAX_SYMBOL_FEEDS` and `PINEFORGE_MAX_INVENTORY_BYTES` in the
  container entrypoint) set a limit; unset or `0` is unlimited and anything
  else that is not a nonnegative integer is a usage error. With a limit set the
  typed refusals (`too_many_symbols`, `too_many_feeds`, the inventory
  incompleteness refusal, binder exit 10) are unchanged and name the limit in
  force. `--tv-compat` (`PINEFORGE_TV_COMPAT`) selects the former values, 256
  and 8 MiB, as defaults; an explicit value, including `0`, wins. The key
  length limit is unchanged. The ambiguous-prefix message of the runner's
  argument parser now lists the new options where they share a prefix:
  `--t` also names `--tv-compat`, and `--m` and `--ma` also name
  `--max-symbol-feeds` and `--max-inventory-bytes`. The exit status, the code
  `run_request_invalid` and its args are unchanged.
- Recorded output series are unlimited by default; 0 or omission of `--limit-output-series` means no limit, while a positive N is the operator's cap and any refusal reports that positive N as `max`. Report-window memory follows the declared count: 6 MiB + 64 KiB × S + a 64 KiB reader with the default I/O sizes.
- Reading a map is cheaper: each map now keeps a fixed read cache of 8 slots
  for the keys and values it has just read, so a repeated `get` or `contains`
  of the same key no longer reads the Store again. The cache adds a fixed 528
  bytes per map identity for a `map<string, float>` whatever the number of
  pairs, is cleared by every mutation of the map and invalidated when the
  Store rolls back an outer transaction, and is never filled from an absent
  key. Results are unchanged. The internal `detail::o1::Store` interface gains
  a pure virtual `rollback_epoch()` for that invalidation; a Store
  implementation outside the engine tree must provide it.
- Reading a script container (string, array, map or object store) is cheaper:
  each Store now keeps two fixed tables of 8 slots, one for decoded object
  headers and one for chunk lookup handles, so a repeated read of the same
  object or chunk no longer descends the scratch index again. The tables add a
  fixed 384 bytes per Store to `bytes_resident` whatever the number of objects
  or chunks, and are cleared before every scratch put, erase and rollback and
  on every scratch failure. Results are unchanged.
- Creating an empty map now writes two header records; its arena and index
  data chunks are published on first write. The Store does this for every
  script container: an object is created with its header record only, so a
  string created with a bound and a UDT object made without a payload behave
  the same way. Declared sizes, the 50,000-pair
  capacity, iteration order and the refusal at the cap are unchanged. Scratch
  exhaustion from publishing a container's data chunks now surfaces at the
  first operation that publishes them (for a map `put`, `remove`, `clear`,
  `copy`, `snapshot` or `restore`) instead of at creation, with the same typed failure
  `report_sink_failed` and `reason: arena_exhausted`. Scripts that create maps
  they never fill can now run where they used to fail at `map.new`.
- The native runner seeks the next unsent delivery through the existing
  partial index, excluding delivered, journal-only and completed-failure
  history from the scheduler's cursor walk.
- Native runner status reports database + WAL bytes, measured bytes per
  committed input, available disk and a growth-based exhaustion projection.
  `--ledger-warn-free-fraction F` (default 0.8) reports an advisory `WARNING`
  without changing readiness or exit status. The default allowance stays
  unlimited.
- `--report-jsonl=delta-v2` adds versioned change-only report records with
  `ratios.as_of_input` on every record, outside the cumulative document, and
  a raw `--delta-base` bootstrap. The envelope bounds emitted bytes and rows
  serialized per input on the 10,000/100,000-input work populations.
  Ratio scheduling is a separate later change; whole-curve passes remain.
  Plain/full and v1 delta bytes are preserved. Ledger tables and checkpoint
  layout are unchanged.
- New run option `series_origin_ms`: the open time, in epoch milliseconds, of
  the first bar of the series the reference ran on. The source host takes it
  as a metadata key (a value that is not finite or not positive changes
  nothing) and the `--syminfo` document of `docker/run_json.py` as a positive
  JSON integer (`0`, a negative number, a float, a string, a boolean, `NaN` or
  `Infinity` fails with `syminfo_unreadable`; absent or `null` applies nothing).
  Declaring it makes `ta.ema`, and the EMAs inside `ta.macd`, `ta.kc` and
  `ta.tsi`, answer `na` for the first `length - 1` inputs and then start from an
  SMA seed, as TradingView does at the start of its series, and starts
  `request.security` at the first whole bucket opening at or after the origin.
  A run that does not declare it is unchanged. The option has no defined
  meaning in a live run. See `docker/README.md`.
- A bounded drawing arena (the line, box and label arenas the generated code
  builds from a script's declared `max_*_count`) now writes in place and keeps
  its slots in blocks of 32 that a checkpoint of the arena shares, like an
  unbound arena's records. A create, a delete or a setter used to replace the
  whole state with a deep copy, so a script that moved a few of its live
  drawings on every bar paid time proportional to the bound on every call, and
  the first write after each script-state checkpoint paid it again; they now
  copy only the blocks of 32 records they write, so they do no per-record work
  in the bound (the first write after a checkpoint still copies the slot
  directory and the creation order, a directory entry and an order index per
  occupant, and deleting the oldest drawing moves the directory's entries).
  The bound, the typed overflow outcome, the slot reuse order, the
  stale-handle behaviour and every value a script reads are unchanged.
- The closed-trade read cache of the trade ledger places rows by count. While a
  run holds no more closed trades than the cache has entries (215,070 by
  default) each trade owns the slot of its ordinal: a read makes one probe, and
  the cache commits only the pages the trades reach (25,000 closed trades hold
  98 pages, 7.8 MB, where four-way sets hold 391, 31.2 MB). With more closed
  trades the four-way sets apply, and the cached rows are dropped when a run
  crosses the capacity in either direction. In a four-way set a hit on the most
  recent entry changes nothing and a hit on another entry ages only the entries
  more recent than it, so a full set replaces the entry touched longest ago. A
  miss is probed once. Every value a script reads is unchanged.
- Known issue ([#836](https://github.com/pineforge-4pass/pineforge-engine/issues/836)): the parity scoreboard counts unmatched trades net instead of gross, so a probe with one engine-only and one TradingView-only trade still grades excellent; counted gross, 24 of the 7,989 graded probes (7,959 excellent and 30 strong instead of 7,983 and 6) and 10 of the 312 open reference probes (301 excellent instead of 311) grade one tier lower, with no trade list changed, and the corrected grader is planned for a release after 1.14.0.
- `strategy_pending_order_fill_qty` reported a wrong `close_only` for some entries: 1 where the fill opens or reverses the position (a market entry followed by a priced stop on the same bar and a short-seed percent entry, #905; a pyramiding entry after a same-bar close; an entry probed inside the callback that queued it) and 0 where the fill only closes (a priced entry that replaced a same-id market order, a frozen reversal, whose reported quantity is now the frozen transaction, and a host-sized `strategy.order` against an opposite position). It now applies the fill's prior-cycle rule and shape rules for these cases. A `strategy.order` with its own quantity against an opposite position now reports the quantity its fill transacts, and `close_only` 1 exactly when that fill opens nothing. While a close the script placed on the same bar is still waiting to fill ahead of the order, the report instead gives the quantity as written, with `close_only` 0, or 1 when the order is in an OCA cancel group. That answer can differ from the fill: in an OCA cancel group it says `close_only` 1 although the fill opens if the close leaves the position flat; otherwise it says `close_only` 0 although the fill only closes if the close leaves a position at least as large as what the order transacts; and the fill can transact less than the quantity as written, for example when the quantity is floored to the quantity step, or when an OCA cancel-group order closes no more than the close leaves. The report is made before the fill and does not account for checks the fill makes at fill time against equity, price and margin (for example, an entry the account cannot afford in whole units). In those cases the fill can differ from the report. Not modelled: fill-time money guards (whole-lot tie, low-value or fractional lot), affordability, margin-call surplus, the close quantity a reversal keeps when a margin call was booked after the script, a refused signal price, an admission refusal, earlier fills of the same pass, and an entry that names its own quantity or a row whose request cannot be read, such as a row held in the source's shadow queue (judged by the prior-cycle rule alone). Fills are unchanged. (#905, #910)
- The C header and docs documented partition 2 for a pure percent-of-equity stop; the engine returns 1 (measured on 1.13.0). The documentation now matches the returned value; behaviour and ABI are unchanged.

## 1.9.1 — 2026-10-31

- A script container (string, array, map or object store) whose scratch
  growth or commit fails now reports the typed scratch failure instead of
  `engine_unclassified_error` with the text `o1 store: put/commit: io_error`.
  When the scratch arena is exhausted the run fails with `report_sink_failed`
  and `reason: arena_exhausted`; when the disk scratch fails (a zero
  `RLIMIT_FSIZE`, `ENOSPC` or `EIO` on the unjailed route) it fails with
  `report_sink_failed` and `reason: scratch_io`. Runs that did not fail are
  unchanged.
- A failed memory allocation in the scratch layer now fails the run with the
  typed `out_of_memory` code. A `std::bad_alloc`, or a `nothrow` allocation
  that returned null, in the command and script scratch backings, the page
  cache, the arena directories and metadata, the store workspace, the
  external-opening readbacks, the owning journal decoders and the spilled
  order book used to end as `scratch_io_failed`, `report_sink_failed`,
  `engine_invariant` or an unclassified error. A real operating-system
  `ENOMEM` from a mapping or a disk operation, an extent limit and arena
  exhaustion keep their existing codes. Runs that did not fail are unchanged.
  The two owning journal-decode helpers declared in `native_order.hpp` and
  `source/market_admission.hpp` are no longer `noexcept`: an allocation failure
  in them throws the typed `out_of_memory` failure instead of returning an I/O
  status. A caller that binds one of these functions to a `noexcept` function
  pointer must update it (since C++17, `noexcept` is part of the function
  type); the same goes for code that asserts they are `noexcept`, and a caller
  inside a `noexcept` function now terminates if an allocation fails.
  Otherwise the change is source-compatible, and every C++ object must be
  rebuilt against the new headers as for any release.
- The container entrypoint no longer compiles a mounted `/in/strategy.cpp` on
  trust. With no `/in/strategy.pine`, it compiles the file only when the
  environment holds `PINEFORGE_STRATEGY_CPP_SHA256` equal to the sha256 of
  exactly those bytes (taken over the frozen copy g++ reads). Otherwise it ends
  with exit 2 and one `run_request_invalid` line (option `generated_cpp`) before
  any compile. `PINEFORGE_ALLOW_UNATTESTED_CPP=1` keeps the old behaviour for
  local use; a hosted caller must not set it. Mounting `strategy.pine` is
  unchanged.
- The container's report wrapper (`docker/run_json.py`, `docker/pf_sink.py`)
  does less work per row. It validates sink trade lines with one plan per
  verified header instead of a generic per-field function, with the same
  accepted set, the same left-to-right refusal order and the same error text;
  it encodes bulk equity rows without a per-row template, with the same write
  boundaries and bytes; and bar tapes whose volume column holds integers, or
  whose prices are written with fixed decimals such as `100.00`, now take the
  packed loader instead of being declined, with the same bars, count and feed
  hash as the slower reader. Trade rows are encoded once and queued before
  they are written (the queue of each column file keeps the existing bounds of
  512 records and 256 KiB, so nothing grows with the number of trades or bars),
  and the equity proof derives the repeat allowed by the run pattern once
  instead of once per batch. A write can therefore be attempted later than the
  row that queued it; a write failure is still published as the same typed
  `report_sink_failed` refusal with reason `scratch_io`, at the same point
  relative to the other refusals. The final report artifact, which the wrapper
  writes once and reads back into stdout, now has a 1 MiB aligned I/O window
  instead of 64 KiB; the columns, the spools and the sink reader keep 64 KiB,
  and the bytes written are unchanged. That is one fixed 1 MiB window buffer
  per report prepared, independent of the report size, the number of recorded
  output series and the number of trades. Reports are byte-identical. The
  change is in the container's Python files only; no C++ object and no C ABI
  header is affected.
- A cohort's target is read from an index built once per generation. A strategy
  that keeps many lots open and has live exits used to canonicalize every
  physical opening again for each cohort target it read, several times per
  ordinary OHLC point. The engine now canonicalizes each physical opening once
  per populated generation, indexes the openings by root in a private
  fixed-size array (at most 4,096 rows of 16 bytes, 64 KiB, kept across
  invalidations), and answers a cohort's target read from the range of its own
  root. The original reader stays as the complete fallback: above 4,096 open
  lots, on an allocation failure, for intrabar and tick input, inside the
  source host's applied callback, and when the index cannot be built for the
  current state. The array is reserved on the first indexed cohort read, even
  for a few lots, and its size does not depend on bars, trades or lots.
  Reports, fills, ids and hashes are unchanged. This entry makes no speed
  claim.
- The closed-cohort origin release searches the roster union once per pass.
  After a close, the adapter's origin-release pass decides which request
  origins can be released. For each open lot it asked, roster by roster,
  whether the lot's opening was a member of that roster, so a pass could touch
  every roster once for each lot. It now collects the origins of all rosters
  once into one vector, sorts it, removes duplicates and answers each lot with
  a binary search; the ordered commands the pass produces are unchanged. The
  vector is private to the adapter, holds at most 8 bytes per stored roster
  origin (up to about 16 bytes per origin while it grows), is cleared at the
  start of every pass and keeps its capacity between passes; it has no fixed
  cap, because its size follows the number of roster origins the engine
  already stores, and it is at most about twice that count (the capacity
  high-water mark), so it adds no growth with bars or trades beyond what the
  rosters already hold. No public header changes and no installed class
  changes layout. This entry makes no speed claim.
- `is_na()` and `na()` accept strings, containers and nullable handles. In
  `include/pineforge/na.hpp`, only arithmetic types had an `is_na` overload, so
  generated code that called `is_na` on a `std::vector`, a `std::string` or a
  `std::map` did not compile. `is_na(const std::string&)` now returns whether
  the string is empty (an empty string is the string `na`, as generated code
  already read it). Only `std::string` itself is read as a string: a type that
  merely converts to a string, or another engine string handle, is present like
  any other type without a missingness protocol. A `ScriptArray` is `na` when
  it is not backed by a store. A plain container such as a `std::vector` or a
  `std::map` is never `na`, so even an empty one is present. A type with an
  `is_na()` member, or with a free `is_na` found by argument-dependent lookup,
  answers through it. `na<T>()` returns `T::na()` for a type that supplies both
  an `is_na()` member and a static `na()`, and `T{}` otherwise, as before.
  Every existing scalar and handle overload keeps its answer. The change is
  header-only templates in a public C++ header: no class gains a member, base
  or virtual, and no C header changes, so `PF_ABI_VERSION` stays 5.
- The command-store cache can be built larger than 64 KiB. The size of the
  command scratch cache is a build-time constant (64 KiB by default). Raising
  it above the default did not compile, because the slot table was an array
  inside the cache object. The slot table is now one allocation made at
  construction, beside the page buffer, with one entry per slot of the store's
  own page size; a failed allocation reports the same typed `out_of_memory`
  failure as the page buffer. The class sets no upper cap on the constant (on
  64-bit targets the sizes are `std::size_t` and the page ids are 64-bit); the
  only limit is memory. At the default size nothing changes: the slot
  function, the admission rule, the resident prefix, hits and misses and the
  bytes are the same, and the documented fixed bound still charges the worst
  case, 198 KiB (202,752 bytes). With the constant raised to 1 GiB and to
  4 GiB the library and every test target build. Seven tests were run once at
  each of those sizes: five pass, and the two that do not are limits of the
  tests (one assumes the cache buffer is smaller than the report curve, one
  needs real file media that the scratch filesystem of those runs, an
  overlay, could not provide), not of the cache. Nothing broader is claimed. The class is in a source-only header: no
  public header or ABI declaration changes.

### Closed-trade reads

- `TradeLedger` gains `entry_id_matches`, `exit_id_matches`,
  `entry_comment_matches` and `exit_comment_matches`: one call checks the index
  and compares the text (an index outside [0,size()) compares as empty). The
  `*_equals` members stay, and the four `BacktestEngine::closed_trade_*_equals`
  wrappers now call the new members, so a script that compares
  `closedtrades.entry_id(i)` with a literal over every closed trade on every bar
  does less work per visit.
- The closed-trade read cache is paged. It no longer doubles with the number of
  trades and discards its entries at each doubling; slots keep a fixed mapping
  and the storage comes in 256-slot pages, so a whole-history scan no longer
  re-reads every row from disk after each cache growth. A non-retiring run of 64
  rows or fewer holds about 62 KB more (one 256-slot page of 312-byte entries
  plus the 2,048-byte page table, against 64 entries before), and a retiring
  run holds at most (retained rows / 256, rounded up, plus 2) pages: three pages
  (about 240 KB, plus the table) for the default 64-row window; both amounts
  depend on the retained window, not on the number of trades.
  `cache_resident_bytes()` and `resident_cache_bytes(rows)` both count the page
  table (2,048 bytes at the default cap of 65,536 rows).
  `docs/pages/memory-management.md` describes the paged cache and its charge.
- Fewer scratch writes per closed trade: a row is written back only when its
  close cause changes (or the row is below the sealed base), an identical
  stored descriptor is not stored again, and the texts of one appended row go
  out as one contiguous write; retirement no longer zeroes on disk what the same
  operation's head release zeroes or truncates again. Reports are unchanged.
- The closed-trade ledger writes about half as often to its scratch files in
  the measured case. In the measured case each closed trade cost four writes
  on the disk scratch route, two to the index file and two to the payload
  file, because the retired head of each file was zeroed after every
  publication. The retired head is now zeroed in whole 4,096-byte blocks
  behind a per-file watermark. Counted on the closed-trade stream test fixture
  (a strategy that closes one trade on every bar: 6,400 closed trades, both
  ids 4 bytes, a report sink writing to a disk file; not a general rate)
  against the engine just before this change, which already includes the
  fewer-writes change above (1.9.0 was not measured), the write system calls
  to the ledger's two scratch files, index and payload together, fell from
  4.004 to 2.048 per closed trade (from about 2 to about 1 on each file). Up
  to 4,095 bytes of the newest retired index bytes (about 24 index records)
  and up to 4,095 bytes of the newest retired payload bytes per file stay
  un-zeroed until the next block completes or a complete chunk is returned;
  the scratch files are anonymous, unlinked and never reopened, and a hosted
  arena keeps those bytes in the run's own chunk (until it is returned or the
  run ends). Reports are byte-identical (pinned on the stream test fixture;
  the 312-probe parity sweep did not move). No public header, class layout,
  `PF_ABI_VERSION` or stream layout changes. The arena routes make no
  `pwrite`; the same block rule applies to their memory writes, where the
  saving is a memory copy of 4 KiB of zeros, not a syscall.
- Class layouts are unchanged and `PF_ABI_VERSION` stays 5; the C ABI
  (`pineforge.h`) is unchanged by 1.9.1.

## 1.9.0 — 2026-10-30

- On macOS, `CMakeLists.txt` now lets one symbol,
  `strategy_reads_trade_history`, stay undefined when linking the shared
  window-plan library (the 1.8.0 known issue). macOS is not supported and no CI
  job builds or tests it.
- Register seven failure codes for the planned supervised report channel.
  With the three run-quota codes they form the ten codes added in 1.9.0,
  numbered 70 to 79 in name order after the existing codes. Nothing emits the
  seven yet; no existing code, argument or exit status changes.

### Closed-trade reads

- C++ callers can compare closed-trade ids and comments in place, including
  embedded NUL bytes, without allocating owning strings. Oversized fields use
  fixed stack chunks.
- Non-retiring ledgers serve sealed closed-trade rows from retained storage.
  Numeric, text and C string accessors return the stored row after sealing;
  writes to sealed rows and reads of physically retired history still refuse.
- Range checks and cache hits cost less on the closed-trade read path. Class
  layouts and `PF_ABI_VERSION` 5 are unchanged; existing 1.8.0 strategy modules
  require no rebuild for these changes.

### Native live webhook transport ownership

An independent curl-owner thread now drives HTTP while the delivery worker
handles the ledger. This addresses accepted deliveries timing out while the
delivery worker waited for the ledger mutex during a checkpoint.
Commands and completed results cross two 256-entry rings, one in each direction.
While idle, each direction can wait up to 20 ms for the other thread to notice
work; there is no wakeup. Queued batches and ledger stalls can add further delay.
`ended_at` is stamped when the delivery worker records the result in the ledger,
so after a ledger stall a successful attempt's `ended_at - started_at` can exceed
`total_timeout_ms`. Timeout settings, retry policy, acknowledgement and recovery
semantics are unchanged.

### Live ledger report-checkpoint layouts

- The ledger open derives the table layouts it accepts from one list of the
  ledger's tables, including report checkpoints: every layout a runner has
  written, each also without `report_integrity`; any other table count is
  refused. A ledger without integrity digests, including one that already has
  the delivery summaries, opens and needs one verified `run` replay before export.

### Native live report checkpoints

The live runner now writes immutable cumulative report checkpoints at K, 2K,
4K, ... committed inputs. `--checkpoint-interval K` sets the first/base interval
(default 1024). For fixed K and bounded per-input report growth, geometric
checkpoints use linear payload storage. Report export starts at the nearest
verified checkpoint P, reading its witness snapshot and C-P tail deltas for
cursor C; the tail approaches half the history just before the next doubling.
The runner README gives the exact report-row and stored-payload bounds.

Checkpoint preparation precedes input admission, which reserves its serialized
cumulative payload. Its separate insert transaction runs after the input
commit and admits its pages within that reservation. A failed checkpoint records
a typed diagnostic and counter and leaves that input durable so the service can
continue. An old ledger gets its first checkpoint
during open/startup recovery, before new inputs; this initial reconstruction
reads the full history. Each boundary still builds an O(T) document for a
report of size T.

Default export and restart verify the report chain only from the nearest
checkpoint onward. `report --verify-full` re-verifies the whole committed chain.
A payload or integrity witness failure falls back to full report
reconstruction; startup failures are published on stderr and in the service
status file's `checkpoint_diagnostic` field.
That diagnostic adds `reason` (`budget`, `build`, `io`) and separate `budget_count`, `build_count` and `io_count` fields while retaining every existing key and the total `count`.

The checkpoint contains report state only. The engine has no state restore
entry point, so restart recovery still replays committed strategy inputs and
validates their state hashes and actions. The diagnostic measurement row prints
the lab's file, WAL, RSS, descriptor and timing values; this release does not
claim those unmeasured values in its documentation.

### Native live report stream updates

All stream modes now retain the cumulative fold for checkpoint
verification. For modules with a matching engine-layout stamp, interval-mode
cumulative documents also carry `ratios_as_of_input` and `ratio_context`; export
refreshes the ratios and marker without changing stored checkpoints.

- **Optional engine-layout query.** The runtime C surface adds
  `strategy_stream_engine_layout_version`. The carried accumulator and
  ratio-interval scheduling described below apply only when this optional
  module export matches `PF_STREAM_ENGINE_LAYOUT_VERSION`. Modules without a
  matching stamp keep the public-report path: full `strategy_stream_fill_report`
  snapshots and exact ratios at every input, even for K > 1. They add neither
  `ratios_as_of_input` nor `ratio_context` and emit no terminal interval refresh.
  The runner prints no warning about a missing or mismatched stamp.
- **Delta JSONL is opt-in; the default stream is unchanged.**
  `pineforge-live run --report-jsonl` and `--report-jsonl=full` emit one
  cumulative `pineforge-native-report/v1` document per committed input, with the
  same bytes and field order as before. `--report-jsonl=delta` is the opt-in
  mode: it emits the ledger's `pineforge-native-report-delta/v1` patch with an
  additional top-level integer `input_cursor`. Other values are refused.
- **Non-ratio per-input report work is flat in appended rows.** For modules
  with the matching stamp, the runner carries a closed-trade high-water mark
  and no longer scans the full closed trade prefix for every input. Delta
  serialization keeps scalar state and array counts; the report accumulator
  carries the equity series for ratios, while every mode keeps the cumulative
  JSON document, accumulator curve and ratio workspace, and engine arrays
  resident with O(report) growth in equity
  points and trades as the cost of one cumulative-document builder, measured
  by `test_native_live_report_memory`: on the lab 10-28 with the default stream
  and default ratio interval, the runner's own `VmHWM` peak RSS was 22,880 KiB
  at 1,000 inputs and 40,024 KiB at 10,000 inputs, about 1.9 KiB per additional
  input, for a native test host that records one equity point per bar (22,472
  KiB and 29,828 KiB, about 0.82 KiB per additional input, for the native market
  example that records none), consistent with the per-bar equity series being
  the difference (the two hosts differ in other ways too); the process
  measurement includes the accumulator curve, retained cumulative document
  and engine arrays; the row omitted
  100,000 inputs because its
  cumulative-stream projection assumes output volume quadratic in the input
  count, exceeding the work deadline for that build. These two points do not
  establish a flat memory bound.
  For modules with the matching stamp, the ordinary live path uses an
  engine-side carried report accumulator for trade materialization, trade
  statistics, equity high-water, drawdown/run-up and the other non-ratio scalars,
  updating only appended rows and replacement tails.
  The batch `fill_report` and existing C exports retain their behaviour;
  `strategy_stream_engine_layout_version` is additive.
- **Optional ratio interval.** `--ratio-interval K` is a positive integer,
  default 1. K = 1 (the default) is unchanged behaviour: every input carries
  the exact batch ratios. For modules with the matching stamp, K > 1 trades
  per-input freshness of `sharpe_monthly`, `sharpe_bar`, `sortino_bar` and
  `sortino_monthly` for work: the same batch routine refreshes them at divisible
  input cursors, the final input and
  export; intermediate deltas retain the last values and add
  `ratios_as_of_input`. An additive `ratio_context.chart_timezone` preserves
  the month clock for export. A pipe/socket whose EOF is discovered after its
  last commit emits a final refresh at the same cursor; stored deltas remain
  immutable. Replay saves a separate full marker parse only for canonical
  deltas whose report equality is checked; rows below a verified checkpoint
  keep the full syntax parse. Exact ratio recomputation remains O(series), at
  every input for K = 1 and at the scheduled boundaries for K > 1. Other ordinary-live
  per-input report work is O(new/replaced rows), including current open lots
  and diagnostics; full JSONL still writes the whole cumulative document.

## 1.8.0 — 2026-10-29

**[1.8.0](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.8.0)**,
paired with [pineforge-codegen 1.8.0](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.8.0).
A minor release. It speeds up the `run_json` wrapper (the wrapper only, not the
engine), adds one unused storage building block to the library, states where
scratch files are placed, carries release-gate and CI changes, and stops
building and publishing macOS. The C ABI version is now `PF_ABI_VERSION` 5,
requiring strategy libraries to be rebuilt for the native order layouts.
The run-failure code catalog adds or removes no code and changes two entries
since 1.7.0: the optional `engine_invariant` reason vocabulary and the expected
ABI number in `strategy_library_incompatible`'s message. The report keys are
unchanged except for two additive diagnostics keys, described below.

- Monthly Sharpe/Sortino month keys for timestamps beyond about 34,800 years from the epoch no longer overflow; in-range results are unchanged.
- The report's annualization diagnostic now uses the engine's initial capital
  on every report path. The path-sink report route (named or unnamed)
  previously omitted it and could drop the diagnostic when the compounded
  return overflowed; metric values are unchanged.
- Strategies that reversed on an entry id the other side had used before kept the wrong position: the reversal's new lot was erased from its entry, so later percentage exits were sized from zero units and closed nothing, the position stayed open, later entries could exceed the pyramiding limit, and the closed-trade rows for those exits were missing. Affected releases: v1.1.0 through v1.7.0. Fixed in 1.8.0. Release 1.0.0 handles percentage exits after a reversal differently for an older, unrelated reason, so it is not a safe version to stay on either. For strategies that reverse on a reused entry id, the per-bar state hash values change (the fix changes position bookkeeping); compare state hashes only between runs of one release, as before.
- In-process callers can again iterate the report's trades and equity curve on
  the default path, as well as the outputs rows, and take their length. Rows
  decode lazily; trades and equity also support `[i]` (new for sink trades).
  The first read freezes the report spool, which then accepts no more rows.
  Iterate before the report's resources close; afterwards iteration raises
  `ValueError`.

### Compatibility and migration

- **Selected windows are public for walk-forward use.** The
  [public contract](docs/pages/public-contract.md#selected-windows-and-walk-forward-use-selected_windows_walk_forward)
  declares the CLI options, capability probe, report policy and versioned C
  headers consumers may build on, with append-only functions and flags in
  1.x. Each walk-forward window is one independent request.
- The macOS report-sink limit recorded for 1.7.0 is no longer listed. It was
  re-examined, not re-measured: the descriptor tests now account for the
  system's write bookkeeping and the stream memory test allows a larger bound
  for macOS page size and allocator behaviour. macOS is not a supported
  platform in 1.8.0 (Linux only), and no CI job exercises these macOS checks,
  so nothing here says the report sink works on macOS.
- **Supported platforms: Linux x86_64 and arm64.** From 1.8.0 the engine is built, tested and published for Linux only: the release carries `pineforge-v1.8.0-linux-x86_64.tar.gz` and `pineforge-v1.8.0-linux-aarch64.tar.gz` (each with a `.sha256`) and no macOS archive, and CI no longer runs macOS jobs. A macOS build is neither tested nor supported.
- Pairs with codegen 1.8.0 exactly. Regenerate strategy C++ with codegen 1.8.0
  and relink every strategy library against the 1.8.0 headers and
  `libpineforge.a`, as for every pair change; replacing the archive alone does
  not update a statically linked strategy library.
- **Native C++ modules require a rebuild.** The native order value namespace
  advances from the previous `pineforge::native_order::native_order_v7` to <!-- verified HEAD -->
  `pineforge::native_order::native_order_v8`. The layouts of `BindOpenings`,
  `OpeningsClose`, `TargetObservation`, `CommandContext` and
  `WorkingRequestCore` changed between 1.6.x and 1.7.0 inside the v7
  namespace, and 1.7.0 shipped without moving it, so a module built against
  1.6.x headers could not be told apart from one built against 1.7.0. The new
  namespace separates them: every native C++ module built against earlier
  headers, 1.7.0 included, is refused and must be rebuilt. Rebuild every C++
  object that includes these headers and relink
  against the matching archive; stale v7 order symbols now fail to link or
  load. Identity types remain in `native_order_v1`. The C ABI version
  advances from 4 to 5 because the adapter and engine headers grew members
  and the C export `strategy_initial_capital` was added since 1.7.0, so a
  strategy library stamped 4 is refused at load
  with the existing `pineforge ABI mismatch: .so reports 4, harness expects 5; rebuild.`
  typed diagnostic in the Python loader, before a strategy entry point is called.
  The caller-allocated C report and trade layouts do not grow.
- The C++ report folds in `include/pineforge/metrics_fold.hpp` now carry
  64-bit month keys; rebuild C++ callers with the matching headers and archive.
- `include/pineforge/detail/o1_store.hpp` is a new internal building block
  that no engine path uses yet (below); its object code is part of
  `libpineforge.a`, which therefore grows slightly.
- Hosts that read the codegen input manifest must recognize the new input type
  `color` (a packed unsigned `0xAARRGGBB` integer default). That is a codegen
  change, described in the codegen 1.8.0 notes; the engine side is unchanged:
  color inputs are still stored and reported as `int64` through
  `get_input_int64`.
- The release harness file `docker/run_json.py` changed (below). The hub image
  for this pair carries the 1.8.0 copy.

### Live ledger resource control

- Ledger writes now reserve payload and SQLite overhead before growth and
  refuse a whole transaction with a typed storage-budget failure. Service and
  ordinary runs keep their unlimited default in this release; requiring a
  service budget remains a pending policy decision. The `--ledger-unbounded`
  opt-out is available for that policy. Offline redelivery accepts the same
  `--max-ledger-bytes` budget.
- Delivery status uses transactional counters and oldest-pending indexes,
  keeping status work independent of action and attempt history. Existing
  ledgers acquire verified summaries in an automatic, one-way migration;
  earlier runners cannot open the migrated database. The summaries add one
  row and up to three partial-index entries per action, plus per-target rows
  and indexes.
- The ledger open derives the table layouts it accepts from one list of the
  ledger's tables: every layout a runner has written, each also without
  `report_integrity`; any other table count is refused as before. A ledger
  without integrity digests, including one that already has the delivery
  summaries, opens and needs one verified `run` replay before export.

### Run profile in the report diagnostics

- **Two additive success keys.** Every executed success report of
  `run_json.py` now carries `diagnostics.run_profile` (`"jailed"` or
  `"unjailed"`, the profile fixed when the run started) and
  `diagnostics.scratch_arena_jailed` (a boolean, true only when the jailed
  profile ran and the native scratch arena admission succeeded). A host that
  needs to know the run was jailed can read them instead of inferring it from
  the arena sizes. The marker records the checked profile and the admission; it
  is not an independent check of operating-system confinement. Failure,
  capability and validate-only documents, and every existing key and its order,
  are unchanged. The replay converter keeps both keys.

### Faster `run_json` report handling

- **Fewer passes over the report sink (#517).** `docker/run_json.py`
  now takes about three full passes over the report sink instead of about
  eleven. The verify pass, which already reads the whole sink for its digest,
  also folds the trade summary, the first and last equity points and the equity
  finiteness check; the annualization block gets a two-point object instead of
  five full re-reads (`point_at`); and the report writer emits flat records of
  exact scalar types with one `json.dumps`, joined in batches fixed at 512
  records and 256 KiB (a string field over 4096 characters keeps the windowed
  path). The sink reader (`pf_sink.py`) is untouched. Trades and report
  bytes are unchanged (identical under the accepted normalization of the timing
  fields in all six measured cells) and peak RSS is unchanged (72.9 MB against
  72.7 MB at 100k bars). Measured on one spot box, four repetitions per cell,
  same tag build and shared library, only the wrapper replaced:

  | bars | script | 1.6.3 | 1.7.0 | 1.8.0 |
  |---|---|---|---|---|
  | 20k | fixed ids | 0.36 s | 4.61 s | 1.77 s |
  | 100k | fixed ids | 1.35 s | 22.31 s | 8.26 s |
  | 100k | unique ids | 5.39 s | 22.99 s | 8.94 s |

  This removes the wrapper's multi-pass cost, and it is a partial recovery: the
  1.7.0 wrapper took about 4 to 17 times the 1.6.3 time on these cells (12.8x,
  16.5x and 4.3x), and 1.8.0 takes about 5 times at 20k bars with fixed ids,
  about 6 times at 100k bars with fixed ids and about 1.7 times at 100k bars
  with unique ids. The gap to 1.6.3 is **not** closed. The engine's own
  per-record sink parse and the dense-script close path are separate work, not in
  this release.

### Metrics-only `run_json` request

- **`--metrics-only[=auto|legacy]` prints the report without its per-bar and per-trade arrays.**
  The document is the ordinary document without `trades`, `equity_curve`,
  `elapsed_seconds` and the two scratch-arena byte counters; every other key
  keeps its name, value and order. A bare option means `auto`. With `auto`, a
  native module that certifies itself takes the engine's no-curve metrics route
  (Sharpe, Sortino, the monthly ratios, the equity summary and the trade
  statistics are computed as the run goes), which saves at least 12 bytes of
  resident memory per bar (the bound the acceptance test asserts); the document
  is byte for byte the one `legacy` prints. A module certifies itself through one new optional export,
  `strategy_metrics_only_capability_v1`; a module without it, `legacy`, or a
  result the runner cannot accept keeps the actual equity curve, as before. The
  option is refused together with, among others, an explicit report sink, a
  phase stream, selected-window options, outputs, a benchmark run or symbol
  feeds. Without the option nothing changes.
- **The reference-run scripts read the renamed range-provenance member.** They
  read a tape's `metrics.json` range-provenance member as `rangeProvenance`
  first; the member's previous name is still accepted until the next minor
  release, and the label the scripts print names the member they read.

### Native live report stream

- **Delta JSONL is opt-in; the default stream is unchanged.**
  `pineforge-live run --report-jsonl` continues to emit one cumulative
  `pineforge-native-report/v1` document per committed input, with the same
  bytes and field order. `--report-jsonl=full` is an explicit alias with
  identical output. The new `--report-jsonl=delta` emits the ledger's
  `pineforge-native-report-delta/v1` patch with an additional top-level integer
  `input_cursor` as the first key of the line (the stored ledger row has no
  such key), beginning at the same commit point as the cumulative stream.
- **The runner no longer rescans the closed-trade prefix per input; delta
  output is linear in the appended rows.** The native `fill_report` call still
  rebuilds the engine's trade and equity/metrics report on each input; removing
  that remaining term needs an engine-side carried report accumulator and a
  separate batch-byte equivalence proof. The runner carries a closed-trade
  high-water mark in every mode. Delta output costs O(new rows) per input,
  avoiding quadratic output as history grows. Runs without a report stream
  and runs with `--report-jsonl=delta` retain only scalar state and array
  counts. Plain `--report-jsonl` and `--report-jsonl=full` retain the cumulative
  document and keep the old O(cumulative document) output cost per input,
  which can be quadratic over a growing run.

### Scratch placement (behaviour of 1.7.0 and later, restated)

- **Where scratch goes and when a run is refused.** The text is in
  [run-failure-codes](docs/pages/run-failure-codes.md) (#518) and restates the
  1.7.0 rules for hosts that place scratch on memory-backed paths. Without an
  explicit scratch directory, a native run with no scratch arena attached
  creates one unlinked command-scratch file at begin, under the nonempty
  `TMPDIR`, or under `/tmp` when `TMPDIR` is unset or empty. If that candidate
  is proven tmpfs/ramfs, the engine falls back to `/var/tmp`, and only when
  `/var/tmp` is disk-backed. If both candidates are memory-backed the run is
  refused at begin: the engine raises `scratch_io_failed`, and the default
  unjailed `run_json` profile refuses first with `run_request_invalid`;
  through the hub entrypoint the refusal surfaces as container exit code 4.
  An explicit `PINEFORGE_COMMAND_SCRATCH_DIR` on tmpfs/ramfs never falls back
  and raises `scratch_io_failed`. Example: in a container image where `/run`
  is tmpfs while `/tmp` and `/var/tmp` are on ext4, a work directory under
  `/run` is memory-backed; a run with `TMPDIR` set there falls back to
  `/var/tmp`. To choose the location, set `TMPDIR` to a disk-backed directory
  such as `/var/tmp`; `PINEFORGE_COMMAND_SCRATCH_DIR` covers the command stores
  only, not the trade ledger or the report files. This is not a change of
  behaviour in 1.8.0.

### Refused internal report sink

- **The typed failure is reported.** When the engine refused the internal
  report sink of the default route, because the scratch arena descriptor, size
  or profile flag in the environment was unusable, `run_json.py` reported
  `engine_invariant` and dropped the failure the engine had recorded. It now
  reports that failure (`report_sink_failed` with reason `arena_backing`). If
  the engine recorded nothing, the previous message is kept. Successful runs
  are unchanged.

### Storage building block

- **Fixed-shape O(1) store for Pine collections (#515).**
  `pineforge::detail` gains a chunked store (`o1_store.hpp`, `o1_store.cpp`)
  whose chunk buffer and resident pages are capped in the constructor
  (`kMaxChunkBytes` 64 KiB, `kMaxResidentPages` 1024) with a typed refusal at
  the cap, and transactions with rollback. Nothing in the engine uses it yet,
  so no run changes. It is tested in `tests/test_o1_store.cpp`, and the
  source allocation gate lists its new sites as unreviewed entries
  (no bound is claimed for them).

### Run-failure classification

- **A storage fault on the scratch that orders waiting requests is reported
  as `scratch_io_failed`.** A read, write or resize fault on the scratch that
  holds waiting requests used to end the run as `engine_invariant`; it now ends
  it as `scratch_io_failed` (a non-retryable `resource` failure), as the
  other scratch consumers already did. A typed failure the storage layer had
  already recorded keeps its own code. This classification adds or removes
  no code.

### Known limits

- **Memory with never-filled pending orders.** On dense scripts,
  memory still grows with the number of pending orders that never fill, by
  about 2.5 kB each. A fix is planned for a later release.

### Opt-in report descriptor in the container entrypoint

- **`PINEFORGE_REPORT_SINK_FD`.** When set, the entrypoint passes
  `--report-sink-fd <n>` to `run_json.py`, so a caller that opened a
  descriptor for the report records can use it through the container. The
  value is forwarded unchanged and `run_json.py` validates it (a number from 3
  up, not 5, different from any phase descriptor); a refusal ends the run with
  the usual entrypoint status. With the variable unset nothing changes.

- **`PINEFORGE_RUN_ID`.** When set, the entrypoint passes
  `--run-id <value>` to `run_json.py` for the report sink header. The value is
  forwarded unchanged, including an empty value, and `run_json.py` validates
  UTF-8 text without NUL; the entrypoint adds no other limit, so a caller that
  needs an id must refuse an empty one itself. Unset, the run id keeps its
  empty default.

### Isolated report channel

- The JSON host reserves the caller's stdout before parsing or loading a
  strategy, redirects native fd 1 to stderr, and writes the report and typed
  failures through the saved descriptor. FD sink records stay on their
  caller-supplied stream, and descriptor collisions with the report channel,
  phase channel, or arena slot use the existing `run_request_invalid` failure.
  Isolation holds only when the harness keeps stdout and stderr separate;
  when they name the same file, the host emits one diagnostic and still runs.
  The library can write the saved descriptor because it runs in this process;
  the descriptor is non-inheritable, so exec'd children do not get it. This
  isolates ordinary native fd 1 output without creating a security boundary.
  Host report text is now encoded as UTF-8 rather than using Python stdout's
  encoding; reports are ASCII, so no difference is expected.

### CI and release process

- **Light jobs on a pinned hosted image.** The light, secret-free CI jobs run
  on a pinned GitHub-hosted image (#514); the AGENTS.md runner
  routing is documented (#513).
- **Actions pinned to commit shas.** Every third-party GitHub Action is pinned
  to a full commit sha with a version comment, and preflight lints it
  (#508).
- **Release guard hardening.** The permission-claim text guard also catches
  backslash-wrapped, bytes-decoded and fullwidth respellings (#506); the
  release ruleset probe lists every branch ruleset and changes no gate verdict
  (#505); the promote-baseline ancestry check and the doc-reverts default base
  fully qualify their remote-tracking refs (#507).
- **Source allocation bound gate.** CI checks the engine and generated C++
  against an allocation-bound inventory with scoped site identities
  (#469). The inventory is not yet reviewed: its entries are unreviewed or
  pending flat-memory work, and the gate fails on a new container site.
- **Release gate reads the post-merge run (#526).** The release gate
  (`scripts/ci_release_gate.py`) now also requires a green, non-skipped
  `ci-post` run of the commit being released, with all Linux x86_64
  and arm64 build legs (Release and Debug) successful. Until now it
  read only the `pineforge/verify` and `pineforge/parity` statuses. When the
  release commit is documentation-only it checks the nearest earlier commit that
  is not (at most 20 documentation-only commits), and every skipped
  documentation-only commit needs a successful `ci-post` run of its own. A newer
  run of the same commit with a failed, cancelled or timed-out build job
  refuses the release; so does any other non-success result. A newer run whose build legs
  were all skipped is passed over in favour of an older full green run. Runs on
  other branches are not counted. The gate only reads results: it changes no
  build or engine behaviour, and its command line is unchanged.
- **Live equivalence row.** Corpus equivalence runs as a required CTest row in
  the live suites (#481).
- **Kernel residuals check.** `scripts/check_kernel_residuals.py` no longer
  reports a free-standing `strings` line as an unruled identifier when no
  symbol, installed header or decoded source literal corroborates it: the macOS
  arm64 Release archive prints a four-byte machine-code run through
  `strings -a`, which the check had read as an identifier. The limit is stated
  in the change: a bare archive identifier with no corroborating evidence is no
  longer detected by this check (#525, checker and its tests only, no engine
  behaviour change).
- **Scratch-on-tmpfs tests ignore co-tenant files.** The default and jailed
  scratch-on-tmpfs tests no longer fail when another job on the same CI machine
  creates files in `/tmp`, `/var/tmp` or `/dev/shm`: the tmpfs candidate is a
  private directory owned by the test, and in `/tmp` and `/var/tmp` only files
  this process creates through `mkstemp` are counted. Tests only, no change to the
  engine or its headers; the stated limit is that scratch created through
  another call in those two roots would not be seen (#521).
- **Post-runner capability canary.** A dispatch-only workflow
  (`fleet-post-capability.yml`) checks that a new post runner VM can run the
  post jobs before it joins the post pool. It has no push, pull request or
  schedule trigger, builds nothing and runs no engine suite (#520).
- **Tests and docs.** The `TIMEOUT 180` ctest property is dropped (#504); the
  run-failure diff tests hold before and after a release reset (#509); the
  doc-reverts test no longer inherits the caller's base (#516); release notes
  for earlier engine releases are backfilled (#510); the three borrowed-fd
  tests compare a descriptor's flags without Darwin's "descriptor was written"
  bit, with diagnostics that name the flag and step that changed (#519, tests
  only, no `src/` or `include/` change); the pytest-backed
  `test_run_json_stream_fastpath` row no longer carries the `fast` label, so the
  pull request release job's `fast` selection, which installs no pytest, does
  not run it (#522, tests only).

### Run-failure catalog

- `engine_invariant` may now carry `reason=order_key_hash_collision` (two order keys whose 64-bit hashes collide are refused instead of one silently replacing the other).

## 1.7.0 — 2026-10-25

This release adds report-sink transport, scratch-backed history and bounded
storage admission, with new C++ views and command-line report routes.
Regenerate strategy C++ with the matching codegen, rebuild every C++ object
that includes an engine header, and relink against the matching engine
headers and archive. Replacing the archive alone does not update a statically
linked strategy library. `get_trade()` and `closed_trade()` now return
`Trade` by value; working-book, journal and cohort accessors return views,
and some reads can now throw on scratch I/O. The C++ epoch namespace is still
`engine_script_run_v19` although the layout of `BacktestEngine` changed (its
trade list is now a `TradeLedger`), so an object compiled against 1.6.x headers
is not reliably rejected at link time: rebuild every object.

### Breaking for hosts

- **Disk-backed scratch and default directory selection.**
  Closing a trade writes `TradeLedger` scratch even without a report sink.
  An attached scratch arena takes precedence over files. Otherwise, report
  and ledger scratch use the configured scratch directory; a path sink
  defaults that directory to its parent. With no explicit directory,
  `resolve_scratch_directory` uses nonempty `TMPDIR`, or `/tmp` if it is
  unset or empty. Only a successful probe proving that candidate is tmpfs
  or ramfs permits trying `/var/tmp`. If that fallback is also memory-backed,
  selection is refused. A failed default-directory query stops with its
  errno; it does not trigger fallback. An explicit directory proven to be
  tmpfs/ramfs is now refused (`ENODEV`), without redirecting it elsewhere. Path
  sinks also refuse non-regular files and, on Linux, tmpfs/ramfs backing, with
  `EINVAL`. The `jailed` profile is unchanged: it requires a sealed arena and
  never creates a backing file or falls back to `TMPDIR`, `/tmp` or `/var/tmp`.

- **Command scratch can refuse a run at begin.**
  `PINEFORGE_COMMAND_SCRATCH_DIR` selects an explicit command-store directory;
  unset or empty uses the default policy above. Default-directory query
  failures and memory-backed directory refusals raise
  `scratch_io_failed` (69), a non-retryable `resource` failure. The host gets
  a failed run status and an error naming the failed candidate and errno;
  the run stops before strategy callbacks and has no successful completion.
  Command creation errors retain the `command scratch create` prefix;
  selection/refusal notes add the candidate details. Report/ledger file
  I/O errors instead use `report_sink_failed`, reason `scratch_io`.

A default `/tmp` or `TMPDIR` on tmpfs/ramfs is not used. Every run without an
attached scratch arena creates its command scratch at begin, so with a
memory-backed `TMPDIR` and no usable `/var/tmp` even a run with no trades is
refused with `scratch_io_failed`. The command scratch needs a disk-backed
directory: `TMPDIR`, or `PINEFORGE_COMMAND_SCRATCH_DIR` for the command stores
only. That variable is not read for the trade ledger or the report files: a
run that closes a trade, spills or writes a report sink without an explicit
scratch directory also needs a disk-backed `TMPDIR`, or its first closed
trade fails with `report_sink_failed`, reason `scratch_io`. This includes
deployments using Docker `--tmpfs /tmp` or Kubernetes `emptyDir` with
`medium: Memory`.

### Report sink and scratch spill

- **Version-1 report sinks.** The additive `report_sink.h` API,
  announced by `PINEFORGE_HAS_REPORT_SINK_V1` and queried through
  `pf_report_sink_version()`, writes `pf-report-sink/v1` to a path or a
  caller-selected FIFO or Unix stream socket. The stream carries equity,
  trades, output rows, events, constants, trace and broker hashes, with
  canonical binary64 spelling, UTF-8 JSON, LF framing, a 1 MiB line limit
  and a final SHA-256 receipt (the seven-count C struct
  `pf_report_sink_receipt_v1`; the trailer counts only the enabled record
  types, always `E` and `T`). `pf_report_t` remains ABI 4.
  With a sink, `trades`, `equity_curve`, `broker_state_hash`, `trace` and
  `trace_names` are NULL with zero lengths; `security_diag` is still
  populated. `total_trades` is the logical total, independent of
  `trades_len`. The library borrows the fd and never closes it; a FIFO
  host must ignore SIGPIPE to receive a typed closed-peer failure.

- **Sink summaries and lifecycle.** Receipt, T-row summary and
  `strategy_report_sink_diagnostics_v1` annualization queries publish
  completion only with the trailer. They do not replay a report. A failed
  or aborted sink has no valid trailer. Setters refuse changes during
  execution or a stream. NULL through either setter refuses removal with
  live equity scratch or sealed trade rows, except that a completed,
  successful fd generation can detach while preserving its receipt,
  summary, scratch and borrowed descriptor. Later reads keep that
  generation's sink shape, including selected reports and envelopes.
  A refused begin does not expose the preceding generation's receipt or
  summary. Each begin checks the borrowed fd's device/inode identity;
  replacing it requires installing the descriptor again, or begin fails
  with `report_sink_failed`, reason `sink_io`.
  A stream-begin request with a sink is refused as
  `run_mode_unsupported`, feature `stream_report_sink`.

- **Native report modes and reader declarations.** C++ clients
  gain `set_report_mode_v1`, `fill_report_envelope_v1` and the separate
  version-1 envelope. Logical counts, capture and external storage are
  distinct. FULL and SUMMARY_ONLY conflict with an installed sink;
  STREAMED requires one. Omitted sequences have `captured=0` unless the
  sink supplies them; completed counts do not count retained tails twice.
  `complete=1` requires the current run to have completed successfully,
  any required equity ratios to be ready and, for STREAMED, a complete
  sink receipt. A host overriding `present_report` must also declare its
  eligibility through `report_presenter_supports_non_full`; without an
  exact adapter it must refuse non-FULL capture.
  `PineStrategyHost` refuses SUMMARY_ONLY (`-5` without a sink, `-4` with one)
  and explicit STREAMED (`-4`); its legacy FULL sink route remains supported.
  `report_pages.hpp` declares value, page, forward/backward visitor and
  separate-text reader contracts. The trade-reader providers and engine
  accessors for those contracts are not implemented.
  These methods do not supply a C/ctypes envelope provider or a complete
  fixed-memory SUMMARY_ONLY host. The separate equity-summary helper
  requires a host-run `EquityMetricsSecondPass` and matching
  `install_equity_ratio_result()` when a second pass is needed; until then
  its four Sharpe/Sortino fields are NaN and the envelope is incomplete.

- **Scratch-backed trade history and report metrics.**
  `TradeLedger` replaces the vector of closed trades. C++ closed-row access
  returns a value; `TradeLedger::read()`, `visit()` and `previous()` reach
  retired history. Rows and text use scratch storage; sink sealing,
  trade-stat accumulators and the three average-percent prefix sums avoid
  rebuilding retired rows for reports. Numeric report folds use
  `numeric_at()` without decoding trade text. Equity metrics can read arrays
  or scratch through a 64 KiB window and generate returns in ordered passes
  without retaining return vectors. Terminal open-position rows are
  reconstructed from retained marks and excursion facts; host excursion
  answers are retained in scratch and reused during reconstruction.
  Source trade sorting and global-exit recuts use `exit_phase_value()` and
  `set_exit_phase()` to translate global indices relative to the sealed
  trade base, preserving exit phases after older rows are sealed.

- **Selected-window sink reports.** Selected runs can write a named
  sink, keep bounded equity tails and trade captures, and derive their
  metrics from scratch instead of copying the selected curve and all trade
  rows. Sealed rows are counted and emitted once in global trade order.
  A live `fill_report` during an open selected sink run is refused with
  `report_shape_unsupported`, shape `live_selected_sink`.

- **Streamed trade history: T records can be interleaved with E records in the
  sink file.** Regenerated scripts that opt into streamed trade history
  (`set_trade_history_streamable`) write T records interleaved with E records in
  the sink file as trades close; the record set and every report value are
  unchanged; consumers must not rely on E-before-T order. When rows are sealed
  and published before the run ends, the byte order of the sink file can differ
  from a run of the same strategy that does not opt in, and so can the file's
  trailer `sha256`, although counts and values are equal; the last exit-time
  rows stay resident until the end, so a run with few trades can be byte-identical.
  The validation corpus C++ is regenerated with the 1.7.0 codegen
  (`89b48cb6e2fe`); its gitlink is `8425ca820c4b`, and the committed
  per-probe trade digests are unchanged.

- **Optional sequences and borrowed native reads.** Native optional
  sequence policies can retain arrays, stream records or fold summary
  witnesses while releasing rows. Summary output-event row indices advance
  by discarded rows, including across repeated calculations. A rewritten
  pending broker-hash row replaces its old summary leaf instead of leaving
  a stale witness. Native working requests, open lots and
  request/placement/pending payloads gain callback and chunk readers.
  `WorkingRequestCore::live()` and `history()` return `LiveView` and
  `JournalView`; spilled references can expire on cache refill or the next
  command, and old-event reads can throw on I/O. `cohorts()` returns a
  logical `CohortView`, synthesizing empty allocated rosters.
  `refresh_point_allowances` and `has_waiting_children` lose their
  `noexcept` guarantee. Opening readback/cursors and `external_openings`
  let enrollment freeze membership without retaining a caller's cursor.
  Borrowed values require the source generation to remain alive and forbid
  host mutation inside visitors.

- **Spilled native working books.** The matcher holds spilled
  rows across sibling sizing, trail observation and other book reads;
  `WorkingRequestCore::hold_live()` gives native hosts the same lifetime
  control. A spilled row stays alive with its returned shared pointer;
  a resident row is still borrowed until the next command. Reused winners
  can use their scanned table location while its generation matches,
  avoiding another book search for that lookup. Group-recipient visitors
  can read paged journal events without invalidating the walk's source
  event. Accepted definitions preserve external opening membership through
  spill; refused requests snapshot and reload their original opening lists.
  A spilled-book read failure is carried through noexcept folds and
  rethrown by continuation and broker-hash readers, rather than publishing
  a truncated hash or terminating in the fold. Journal retirement stages
  fallible reads before changing its retained window.

- **Admitted scratch-table storage.**
  `PINEFORGE_HAS_SCRATCH_TABLES_V1` announces
  `strategy_set_scratch_tables_v1`, which selects disk scratch or a fixed
  memory slab before execution, independently of report capture. Explicit
  maxima include distinct historical keys, erased keys and generated
  successors; `K_q/B_q` are reserved zero and `V` cannot exceed 27.
  All-zero bounded maxima select the default admission policy: finite
  batches reserve `R=2*bars`, and streams without a declared lifetime
  reserve 65,536 roots. The other defaults are 8,192 erased-minima keys,
  4,096 partial-cycle keys, 4,096 cohort IDs and 27 exit-rank IDs, with
  fixed key-byte allowances of 3,145,728, 2,101,248, 1,048,576 and 6,912
  bytes respectively. Exceeding a region fails; it never grows the slab
  or falls back to disk.

- **Inherited scratch arenas and opt-in admission (related storage changes).**
  The arena can serve report scratch, command stores, ID-pair
  tables, ordered folds, successor roots and openings.
  `PF_SCRATCH_ARENA_FD=5` and `PF_SCRATCH_ARENA_BYTES` select its backing.
  A host requiring an arena calls
  `strategy_require_report_scratch_arena_v1` on each handle before execution;
  `run_json.py --profile jailed` does this on every fresh handle.
  Missing or inadmissible backing fails with `report_sink_failed`,
  reason `arena_backing`. On Linux this admission requires a memfd with
  `F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL` and neither `F_SEAL_WRITE` nor
  `F_SEAL_FUTURE_WRITE`, independently of `PF_SCRATCH_ARENA_JAILED`;
  an ordinary file is refused. Other platforms use an attached regular-file
  arena. Unjailed hosts need not opt in. Environment attachment occurs
  through this call or installation of a report sink. Without
  `PF_SCRATCH_ARENA_FD`, the attachment helper is a no-op and
  `PF_SCRATCH_ARENA_JAILED` is not consulted; the explicit admission call
  still requires an arena. With the fd configured,
  `PF_SCRATCH_ARENA_JAILED=1` also requires sealed-memfd backing.
  `PF_SCRATCH_WINDOW_BYTES` sets the total mapping cap, default 32 MiB,
  rounded down to platform pages; invalid/sub-page values are refused.
  Each command store has a one-chunk minimum and capacity equal to the
  arena's provisional 1/16 share rounded down to 1 MiB chunks.
  Crossing that share carries `arena_exhausted`, including the
  needed-arena lower bound. `pf_report_scratch_arena_stats` exposes
  attachment-wide high-water and supplied bytes outside report/hash bytes.
  **A successful new arena attachment sets process-wide SIGXFSZ to
  `SIG_IGN`; detach does not restore it.**

- **Command scratch backing and byte budgets (related storage changes).** Source and
  native run setup provision the command, trade and dependency stores
  through the production backing. The store supplies transactional
  put/erase, rollback, stable handles, ordered readers and content/state
  digests. The reference definition refuses page sizes above 1 MiB or page
  counts above 16 Mi, key or value lengths at least 2^61 bytes and handle
  exhaustion at 2^62. Invalid transaction/durability requests are programming
  errors; a backing failure leaves a rollback-only transaction.
  `PINEFORGE_COMMAND_SCRATCH_MAX_BYTES` admits a positive decimal uint64
  budget shared by the environment-backed command stores created on the
  same thread; malformed values fail with `scratch_configuration_invalid`.
  Backing faults and budget exhaustion return store-level `io_error`;
  exit/trade command-scratch consumers surface these as `scratch_io_failed`.
  Carried arena failures retain their typed reason through rollback and
  state-hash reads.

- **Scratch I/O buffering and exit-scope cleanup.**
  Command backings use up to 64 KiB of read-cache page bytes per store,
  at most 192 KiB for three stores, plus metadata. Pages outside the
  supported cache geometry bypass it. Trade payloads gain a buffered tail.
  Scratch-file page-cache advice is charged by bytes rather than every
  chunk. Logical I/O observations still count cache hits.
  `kExitScopeEraseBatch=64` batches scope cleanup into transactions of at
  most 64 erases. `ExitScratchScope` retains teardown faults during
  unwinding and raises them at a throwing boundary; a cleanup failure
  cannot silently become a successful run. Its `teardown_failure` is
  run-local diagnostic state, excluded from the broker-state hash.
  These changes do not establish a bound on total writes or cleanup time.

- **Bounded resident command journals.** The working book and older
  journal, chain and receipt populations spill to scratch. The journal's
  non-codec resident limit is 2,048 events; spill pages hold at most
  32 events and 32,768 bytes; spilling keeps at least 128 newest events
  resident. A page closes before the next event that will not fit.
  When paging is required, a single event above 32,768 serialized bytes
  fails with `report_sink_failed`, reason `scratch_io` (EFBIG), even
  without a report sink. External opening lists count toward this limit.
  Spilled-book reads reuse a resident journal definition when available.
  Admission records share one codec; the non-owning birth scan rejects
  unknown causes as `corrupt`, and filtering a retired prefix refolds
  the retained tail. Cohort and group receipts have absolute retained
  bases and lifetime counts; consumers fold receipts before retiring
  them. Group receipts below the retained base assert in Debug and throw
  `out_of_range` otherwise. Adjustment chains longer than 256 links
  keep their IDs externally; use `prior_adjustment_count` and
  `visit_prior_adjustments` to read the complete chain instead of only
  the event's inline IDs.

### run_json and CLI

- **Binary bar inputs and conversion.** `run_json.py csv2bin
  --chart|--feed --symbol SYMBOL --tf TF IN.csv OUT.bin` writes headerless
  48-byte little-endian `pf_bar_t/v1` rows, a JSON sidecar and, for feeds,
  `.close.bin` close times. The sidecar is published last after durable
  replacement; a refusal exits 2 without publishing it. `--ohlcv-bin` and
  binary symbol feeds use mapped input and the borrowed-feed setter.
  A symbol-feed index may select the binary chart; exactly one chart source
  is required, and an index chart and explicit binary must name the same
  file. `--verify-bin full` is the default; `sidecar` skips digest comparison,
  while both modes check sizes, metadata and timestamp order.
  Selected-window charts still require CSV; binary symbol feeds are
  supported. The capability probe advertises `bars_bin_version=1` only
  with the required borrowed-feed support and
  `selected_window_bars_bin_version=0`.

- **Streaming JSON report assembly and named-sink stdout.** With
  a complete sink-v1 API, unjailed `run_json.py` uses a temporary path sink
  by default and streams report arrays back from the strict reader instead
  of building an owning result document. `--report-sink PATH` retains the
  stream: stdout becomes the summary projection, replacing `trades` in
  place with `report_sink: {path, schema, version, run_id, counts, sha256}`
  and omitting `equity_curve`. The trade and equity arrays remain in the
  sink file. `--run-id` selects the run ID and `--spill-dir` selects the
  scratch location. The default sink directory is checked for disk backing,
  with `/var/tmp` as fallback; failure raises `run_request_invalid`,
  option `arguments`, naming `TMPDIR` and the rejected candidates.
  An explicit `--spill-dir` is passed to the engine without fallback.
  Ordinary and selected runs with a library exporting
  `pf_report_scratch_arena_stats` add
  `diagnostics.scratch_arena_high_water_bytes` and
  `diagnostics.scratch_arena_bytes`, including zeros without an attachment.
  Unless the profile is jailed or the run uses the fd route, the report JSON on
  stdout is now assembled through an unlinked temporary file in the default
  temporary directory or `--spill-dir`, also for a module without a sink API
  (1.6.3 assembled it in memory), so such a run needs writable temporary storage
  the size of the report.
  A module without any sink API keeps the legacy route unless a sink was
  explicitly requested; a partial or incompatible sink API is refused.

- **Jailed and fd CLI routes (related storage changes).** `--profile jailed`, also
  selected by `PINEFORGE_RUN_JSON_PROFILE=jailed`, installs bounded scratch
  tables and requires the inherited arena on every fresh handle.
  The default is `unjailed`. Jailed runs refuse path sinks and `--spill-dir`
  and leave the sink off unless `--report-sink-fd N` selects a stream.
  Jailed and fd stdout assembly creates no report artifact file; the
  sink-off jailed array report still occupies memory.
  The fd route emits summary/provenance JSON without reading its own sink.
  It requires `3 <= N <= INT_MAX`, reserves fd 5 for the arena, and refuses
  path/fd combinations, `--bench`, validation-only runs and a shared phase
  fd. `--report-sink-format` defaults to 1; format 2 is refused in favor
  of the external transcoder. Explicit `--report-mode FULL` keeps the legacy
  report route; SUMMARY_ONLY and STREAMED fail before input or library
  loading with catalog code `report_mode_unsupported` (65), arguments
  `mode` and `contract=pineforge-report/v1`, because this ctypes host has
  no envelope provider bridge.

- **Sink finalization and JSON conversion.**
  `pineforge-sink-finalize` verifies an inherited stream, counts, SHA, run ID
  and ordering before publishing a retained file, or forwards provisional
  verified lines with `--out -`. Its options include `--in-fd`, `--out`,
  `--run-id`, `--spool-dir`, `--max-bytes` and `--receipt-fd`; stdout mode
  requires a positive byte cap and a separate receipt fd.
  `pineforge-sink-to-json` reads a retained regular file with `--in` or
  `--in-fd`, presentation from `--stdout-json` or `--stdout-json-fd`, and
  requires `--out - --max-bytes B`. It verifies before emission, replays
  arrays, drops invalid presentation metadata with diagnostics and bounds
  metadata capture to 2 MiB. Valid metadata includes
  `diagnostics.annualization`, `diagnostics.phase_timing` and a null
  `calendar.session`. Finalizer version `1.1.0` writes typed-refusal fields
  to the receipt when `--receipt-fd 2` reserves stderr; with a different
  receipt fd, those fields appear in a separate stderr JSON diagnostic.
  Both tools use exit 2 for usage, 3 for malformed input or line/order
  errors, 4 for receipt verification, 5 for I/O, 6 for an incomplete sink,
  7 for an internal error and 8 for exceeding the byte cap.
  An overlong LF-terminated line is 3. Consumers must discard stdout on
  any nonzero exit and require successful completion.

- **Strategy-runner sink opt-in.** `PINEFORGE_REPORT_SINK=1`
  requires sink-v1 and reads reports through it. Each probe prints a
  `sink_canary:` line including bytes, records, trades and equity count
  checked against the engine receipt. `PINEFORGE_KEEP_REPORT_SINK=all` or
  a probe list keeps named mode-0600 temporary sinks and prints
  `sink_kept:` paths. `PINEFORGE_CANARY_LOG` retains the sweep's canary
  lines; the corpus subset command adds a second, sink-on pass.
  `PINEFORGE_SUBSET_SINK=0` skips that second pass for a developer loop.

- **Bounded scratch in the HPO example.** The throughput
  `grid_search_repro.py` example installs the default bounded scratch
  manifest on each fresh trial handle and checks run status before ranking
  its results. A failed trial cannot enter the ranking.

### Run-failure codes and refusals

- **Append-only run-failure numbers.** The 64 codes in v1.6.3 keep their
  numbers 1 through 64; `none` stays 0. New codes are
  `report_mode_unsupported=65`, `report_sink_failed=66`,
  `scratch_capacity_exceeded=67`, `scratch_configuration_invalid=68`
  and `scratch_io_failed=69`; `kRunFailureCodeCount` is 70.
  The C failure getters return names.

- **Typed storage failure details (related storage changes).** `report_sink_failed`
  is a non-retryable `engine_fault` and distinguishes `arena_exhausted`,
  `arena_io`, `arena_backing`, `scratch_io`, `sink_io`,
  `sink_peer_closed` and `sink_exhausted`. Exhaustion diagnostics can
  carry arena, claimed, high-water and needed bytes, store identity, or
  sink bytes and cap. File I/O failures of the native journal, chain and
  opening spill storage also raise
  `report_sink_failed`/`scratch_io`, with or without a sink; arena
  backing failures retain their arena reasons. Auxiliary ID-table,
  ID-pair and placement-file I/O use `scratch_io_failed`, and so do the
  spilled book's row and link tables and the successor-root index, which
  carry their I/O errors as auxiliary scratch errors.
  A `run_json.py` `report_sink_failed` line mirrors `reason`,
  `high_water_bytes` and `arena_bytes` from its arguments at the top
  level when present. Binary inputs extend `chart_bars_unreadable` and
  `symbol_feeds_refused` reason vocabularies.

- **SUMMARY_ONLY capture refusals (X1, N5).** Without a sink, an execution
  observer and SUMMARY_ONLY are refused together in either call order. A non-null
  observer setter returns `-2` while the v1 mode or pending legacy
  equity mode is SUMMARY_ONLY; clearing it remains allowed while quiescent.
  With an observer registered, `set_equity_report_mode(SUMMARY_ONLY)`
  returns `PF_REPORT_MODE_REPLAY_UNAVAILABLE` (`-5`) without changing
  the pending mode; `set_report_mode_v1(SUMMARY_ONLY)` also returns `-5`.
  Begin refuses a selected window or observer with either SUMMARY_ONLY
  setting and no sink, before run callbacks or bars, with
  `report_mode_unsupported` (65), arguments `mode=SUMMARY_ONLY` and
  `contract=pineforge-report/v1`. Drop the window or observer, or select
  FULL; bounded capture uses STREAMED with a sink.
  The envelope read's `-5` capture check judges only an admitted capture.
  Configuring a window for the next run does not invalidate the envelope
  of an already completed SUMMARY_ONLY generation.

- **Codec-bound execution preparation.** Native hosts that call
  `bind_journal_codec` now get `PreparationError` with
  `CoreFailure::UnsupportedTransition` from plan-form
  `WorkingRequestCore::prepare_execution`, before state changes.
  The plan's noexcept installation cannot report codec I/O failures;
  refusing preparation avoids a later `std::terminate`.

- **Nonfinite sink equity is refused.** The path and fd writers
  reject nonfinite E-row `equity` or `open_profit` before writing the row,
  using `report_result_invalid`, `reason=nonfinite` and
  `field=equity_curve.equity` or `equity_curve.open_profit`.
  The converter and finalizer refuse a null in either E field with the
  same code/arguments and exit 3, even with a valid receipt.
  The v1 schema keeps `f64?` for compatibility; the writer does not emit
  null E values. For multiple defects, streaming checks the earliest
  released point, equity first; completed array/metric routes check
  final `open_profit` first, so the reported field can differ.

- **Resource retries and boolean arguments.** The `resource`
  class no longer implies retryability. Read each code's `retryable`:
  `scratch_capacity_exceeded` and `scratch_io_failed` are not retryable;
  `out_of_memory` still is. The catalog adds the argument kind `boolean`,
  used by `run_aborted.strategy_started`; `strategy_get_last_error_args`
  emits it as JSON `true` or `false`.

- **A latched `report_sink_failed` yields an empty report.**
  Every later report read returns NULL arrays and zero counts instead of
  retrying failed storage, including native spill failures with no sink
  and a sink failure at finish time after execution succeeded. The typed
  status, code, arguments and message stay latched. Other failure codes
  retain their partial-report behavior.

- **Cooperative SIGTERM abort.** The opt-in process-wide
  `pf_run_abort_install_sigterm_v1`, `pf_run_abort_requested_v1` and
  `pf_run_abort_restore_sigterm_v1` API lets a batch stop after its
  in-flight input bar. `run_json.py` blocks SIGTERM from startup on
  platforms with `pthread_sigmask`, until the native flag-only handler
  can take ownership; an earlier pending signal is reported before start.
  It publishes `run_aborted`, exits 1 and leaves no sink trailer.
  Arguments `bars_count` and `strategy_started` are mirrored as
  `bars.count` and `strategy_started`; the abort document carries no
  retryable field. An abort during report assembly also clears sink-owned
  sequence arrays while preserving security diagnostics and scalar fields.

### State hashes

- **Broker-state hash values of Pine source-layer runs on 1.7.0 differ from
  1.6.3; the domain tags are unchanged.** The tags stay
  `pineforge-broker-state/v19` and `pineforge-source-adapter/v4`: the recipe
  gains folded state and changes what some folds contain (the causes are
  listed below), and the placement retirement rules deliberately change
  values inside the retirement epoch. A host that stored hashes from 1.6.3 or earlier
  will see different values on 1.7.0 for every run of a Pine source-layer host
  (`PineStrategyHost`): `strategy_broker_state_hash`, the per-bar
  `pf_report_t::broker_state_hash` rows, and `strategy_stream_state_hash`,
  which folds the broker-state hash. A stored hash will not match a recomputed
  one; compare these hashes only between runs of one release. A bare native
  host folds only the constant `source:none` for the source layer, so none of
  the causes below applies to it. Apart from the last cause, the changes
  alter hash values only (the re-pin commits report unchanged trades, counts
  and curves); the last cause, the pending-key change, also alters trades in one measured
  configuration. Causes:
  - the trade command store: the host extension folds a presence flag and, when
    the store exists, its state digest (order id, next handle, record count and
    every live row's handle, key and value, independent of backing and cache
    placement); after a run releases the store the same presence and digest
    bytes are folded (the scratch-storage state);
  - the exit command store: the adapter folds, right after its domain, a
    presence flag and, when an exit scratch exists, the run identity, presence
    flags for its version provider, its lots callback and its working callback,
    and the exit store's presence flag and state digest (same contents as
    above); the exit context's temporary scope-allocation counter is
    not folded (LAB-QUIETFIX), which is not a difference from 1.6.3, which
    never folded it;
  - retired limit-only placements (O1W): a terminally filled, non-revivable
    limit is erased from the hashed placement sequence and survives only in the
    placement table's high-water, erased-row count and erased-identity digest,
    and a filled-exit placement folds an extra marker; hash values change
    wherever such a limit retires;
  - placement retirement rules: entry and order placements retire by
    their script-bar open time instead of an input-bar index (on a chart that
    aggregates input bars, 1.6.3 kept every entry row of the run), and for the
    dormant exit legs of one origin, exit id, family and entry only the oldest
    is kept as the representative, with superseded dormant legs released (except a dormant leg that
    was not withdrawn while its origin is still open: it is kept until its position cycle ends, see
    Costs that remain); the retired rows leave the hashed
    placement sequence, so hash values change wherever such a placement
    retires;
  - settled bracket families (O1W): wholly settled families are archived out of
    the working families; when any is archived the adapter folds a versioned
    part (`pineforge-settled-bracket-families/v1`, the family count and a keyed
    digest) after the working families, and it is absent when none is
    archived;
  - `strategy.close("")` and `strategy.close_all()` keep a pending entry's real
    id as its replacement key (it was an empty string), and the hash
    folds every pending entry's key, so a hash taken while such an entry is
    pending differs. A same-id `strategy.entry` re-issued behind such a close
    now replaces the pending entry instead of opening a second one, as
    TradingView's order-id rule requires; one measured random reversal
    configuration (seed 837832, magnifier 1, margin 0, pyramiding 1) therefore
    closes 89 trades instead of 90 (the lost trade was an exact duplicate
    short opened beside the first). Reverting only the key capture restores the
    90. TradingView equality of the exact close-then-reissue sequence is not
    proven.
  The cohort table, the consumed partial-exit cycles, the admission-event
  journal, the exit phases, the source-money fold and the scheduler's consumed
  digests were rewritten to bound memory; the source comments state that their
  bytes are unchanged. See the public contract's rule on state-hash recipes
  ([public contract](docs/pages/public-contract.md)).

### Adapter behavior

- **Adapter history retirement.** Origin/cohort receipts, bracket
  rosters, historical IDs, successor roots and position tails use retirement,
  bounded resident windows or scratch instead of retaining all history in
  RAM, except that rows pinned for the current position cycle and one record
  per settled bracket family stay in process memory (see Costs that remain).
  Named-exit retention preserves closed-origin exit evidence while its
  position cycle still holds the side. Placement aging uses script-bar time.
  The reissue scan memoizes its first witness and scans new candidates
  incrementally; eligible terminally filled named limits retire, while
  global filled limits remain revival evidence. Settled bracket families
  are archived and restored before append or a consumed-leg probe.
  The partial-exit-cycle sorted hash fold is maintained on mutation rather
  than rebuilt at each hash read; its mutations are not constant-time.

- **Bracket cancels of members no longer working.** When an exit
  bracket family is cancelled, members the kernel no longer works,
  including settled members, record a `NotWorking` outcome against one
  never-issued incarnation (`UINT64_MAX`) of the same run, in roster order.
  Working members keep their own handles. Recorded cancel targets therefore
  do not depend on whether non-working rows have already been retired.

- **Entry incarnation numbers can differ from 1.6.3 after a same-id re-entry
  behind a full close.** The public C ABI value
  `strategy_closed_trade_entry_incarnation`, the C++ `Trade::entry_incarnation`
  and the `entry_incarnation` of the sink T records and the `run_json` trade
  rows can differ from 1.6.3 in scripts that reissue an entry with the
  same id behind a full close: the superseded definition is no longer
  submitted, so it no longer takes an incarnation number. Numbers stay
  non-zero, unique and monotonic; `entry_id` is unchanged. `pf_trade_t` has no
  such member and is unchanged.

- **Store-once bars and bounded calendar views.** Native bar views,
  the chart scheduler and the magnifier share borrowed input or generate
  bounded path segments instead of copying whole feeds and completion
  arrays. `PINEFORGE_HAS_SYMBOL_FEED_BORROWED_V1` announces
  `strategy_set_symbol_feed_borrowed_v1`, which requires bars and close
  times to outlive their installation and refuses stream-begin while
  installed. N-day `request.security` partitions are generated on demand
  with a window of 16 period opens. Calendar memo and certified-cycle span
  buffers are reserved once.

- **Fixed N-day request bars across a DST change (F16/F17).** On the 1.7.0
  development line, `2D` and longer `request.security` bars could use the
  wrong trading dates when increasing feed timestamps resolved to session
  dates that went backward across a clock change. This is fixed in 1.7.0;
  v1.6.3's stored-table builder handled these dates correctly.
  `make_multi_day_period_source` now selects a calendar-year rescan for
  that case, keeping the first stamp per date, chart before auxiliary
  feed, in `kUnorderedRescanDays=366` date slots. The usual ordered path
  and its 16-open window are unchanged.

### CI and docs

- **Scratch sizing and ABI inventories (related storage changes).** The public
  scratch-table and arena documentation distinguishes policy admission from
  a certified bound. The arena estimator accounts for the ordered fold,
  excludes openings for its stock-source profile and reserves the three
  command-store shares in its closed form.
  `scripts/emit_abi_export_list.py` emits checked runtime and independent
  native C inventories as TSV, to stdout or atomically through `--output`;
  overwriting requires `--force`.

- **CTest sharding and Debug defaults.** `scripts/ci_verify.py
  --ctest-shard I/N` accepts `1 <= I <= N <= 8`. Multi-shard runs support
  release, debug, sanitizers and kernel, with deterministic SHA-256
  name assignment and registry, selection and execution evidence for
  `ctest-shard-union/v1`; the full union is required for a verification
  verdict. Debug and sanitizers exclude the pinned `slow` rows by default.
  Release, kernel, native and runner-only live profiles have no default
  exclusion. Release is the gate for the slow rows; Debug's default is
  not full-population verification. PR CI selects only `fast` rows;
  post-merge Release, kernel and native run every registered row, while
  Debug and sanitizers retain their default `slow` exclusion.

- **Ownership manifest controls run in four CTest shards.** The same
  loader-discovered cases keep every assertion and the 180-second timeout per
  row; a cheap guard checks complete, disjoint assignment for shard counts
  1 through 8. Preflight continues to run the complete unsharded suite. This
  was already in the v1.6.2 and v1.6.3 sources; it is first documented here.

- **Selected-window completeness.** (Already declared by the v1.6.2 and
  v1.6.3 sources; first documented here.) The image declares selected-window
  contract revision `1.3`: the section-4 producers and manifest are present,
  `value_ownership` is `complete`, and revision `1.3` pairs only with a
  `complete` receipt. `docker/run_json.py --capabilities-json` reports
  `capabilities.selected_window_contract_revisions` as `["1.3"]` on a
  supported runtime and `[]` otherwise. A parity build declares
  `1.3-parity`; a tuple holding both is invalid. The selected-window wire
  version stays 1, the phase version 1 and the fingerprint/schema version 2.

- **Corpus regeneration tooling.**
  `scripts/regen_corpus_cpp.sh` makes its fetched codegen checkout readable
  by the runtime image's non-root user and prints the last three stderr
  lines when transpilation fails.

### Costs that remain

- **1.7.0 is slower than 1.6.3 on some scripts.** The cause is scratch-file
  reads and writes per bar that 1.6.3 did not make. Measured on Linux machines
  of one type (16 vCPU, GCC 13.4, mean of four repetitions) over six benchmark
  scripts, the two median scripts of the parity sweep take 1.1 and 1.6 times as
  long as on 1.6.3 for compile plus run (1.1 and 3.3 times for the run phase
  alone), and the worst of the six takes 5.7 times as long (16.2 times for the
  run phase alone). The six are not a sample of all scripts, and the results
  are identical in every one of those six measured cases. The fix is planned for 1.7.1, with a
  target of at most 1.1 times the 1.6.3 run time on every script in the
  measured set. These figures were measured through `scripts/run_strategy.py`,
  which installs no report sink unless `PINEFORGE_REPORT_SINK=1` is set (it
  was not), so the 65,536-row closed-trade cache described below was in
  effect. The release image's `docker/run_json.py` default (unjailed)
  profile installs a temporary report sink on every handle, so there the
  cache holds 128 rows and a script that loops over its closed trades reads
  them from scratch files on every pass: one measured example,
  one run each started together on one 16 vCPU machine, took 74.18 s on
  1.6.3 and did not finish within 1800 s on 1.7.0, where the run was
  stopped at that limit. The trigger is a report sink installed together
  with a loop over more than 128 closed trades. Not affected:
  `scripts/run_strategy.py` without a sink, which the hosted case runner,
  the verifier and the sweep run (the same example takes 107.2 s there, mean of
  three runs; the corpus-parity canary pass sets
  `PINEFORGE_REPORT_SINK=1`), and the HPO native adapter, which installs no
  sink.

- **Script state keeps its resident layout.** No paged or external store for
  Pine script state (arrays, strings, maps, matrices, user-defined type
  instances, Series and indicator history, drawing objects) is part of this
  release. The engine's own containers for it (`series.hpp`, `matrix.hpp`,
  `generic_matrix.hpp`, `drawing.hpp` and the `ta_*` sources) are unchanged
  from v1.6.3 and stay in process memory, so a script that grows one of them
  grows resident memory with it. The paths whose resident memory is bounded
  are the trade-ledger rows, the sink writer and the command journals
  described above; the files they spill to grow with the run, and the trade
  rows are O(T) on disk in a writable scratch directory even with no sink.
  Without a report sink the equity curve stays in process memory (one point
  per script bar) and FULL reports build owning arrays. With a report sink
  installed the engine keeps only the editable tail of the curve in memory
  and writes the rest to scratch, on the Pine host's legacy FULL sink route
  as on the native route. `PineStrategyHost` cannot select `STREAMED` or
  `SUMMARY_ONLY`.

- **Pending-book reads still depend on the candidate population.** Let R be
  live handles plus staged same-bar commands, pending entries, bracket legs,
  fill-recalculation requests and shadow requests, before duplicate exit
  legs are collapsed; journal history is excluded. `projected_pending_size()`
  and `copy_v1()` now skip predecessor and sibling comparisons for non-exit
  rows. Exit rows still scan predecessors and siblings. The worst case,
  already present in v1.6.3, remains O(R²) candidate operations for size or
  a late indexed copy, and O(P R²) for a full indexed walk of P projected
  rows, reaching O(R³) when P=R. String comparison, payload reconstruction
  and backing I/O add costs.

- **Pyramiding and cohort exposure keep population-dependent work.** In the
  configured pyramiding-above-one close-ledger path, booking scans retained
  opening records for the armed incarnation, named ID and remaining
  quantity, then removes depleted rows; the held-record check sums them
  again. `cohort_exposure_for` repeatedly searches `live_units_by_origin`
  and origin positions to fold units in roster order. Its rosters and
  live-unit/origin indices depend on the position population. These paths
  do not establish a whole-run time or memory bound.

- **Full arrays and borrowed-string compatibility still cost memory.**
  FULL owning reports grow with captured sequences. Legacy C closed-trade
  string pointers materialize requested rows until the next run, and
  terminal-row pointer compatibility retains the prefix through the
  requested row. C consumers needing bounded transfer buffers use the
  report sink; C++ hosts can use `TradeLedger::read/visit/previous`.
  Their `Trade` values own text; they do not implement the declared
  separate-text or paged trade-reader contracts.

- **Spill storage and repeated passes still cost time and backing space.**
  Scratch digests walk live records and their bytes. Settled bracket
  families retain one fixed record per archived family in a resident map.
  Cold journal/book reads can reconstruct owning definitions and reload
  pages. Partially occupied ordered-index nodes are not rebalanced on erase,
  and committed journal pages stay in a reuse pool. Sink metrics and JSON
  output replay ordered records; output-column conversion performs a replay
  per column plus emission preflight. Exit-scope cleanup still seeks and
  erases each record, although commits now batch up to 64 erases.

- **A failed read of spilled storage can end the process.** Some reads that
  now come from scratch files reach callers declared `noexcept`, so an I/O
  error or an allocation failure there calls `std::terminate` where the run
  should fail with a typed code such as `scratch_io_failed`. Two paths can
  terminate; the C accessors fail silently. `NativeExecutionConsumer::first_command_after` is `noexcept` and
  bisects `WorkingRequestCore::history()`, a `JournalView` whose events past
  the 2,048-event resident limit are read back from spill pages; it is
  reached from the Pine adapter's `visit_commands_after`, from `native_events`
  and from `strategy_native_events_v1`. `WorkingRequestCore::commit(MutationPlan&)`
  is `noexcept` and writes through the journal codec that `bind_journal_codec`
  attaches, so a failed write terminates; no production code binds that codec
  on a `WorkingRequestCore` in this release, so only a host or test that does
  reaches it. The C accessors `strategy_closed_trade_entry_id`,
  `strategy_closed_trade_exit_id`, `strategy_closed_trade_exit_comment`,
  `strategy_closed_trade_close_cause` and
  `strategy_closed_trade_entry_incarnation` swallow a failed ledger read
  and answer as for an out-of-range index (NULL, -1 or 0) without setting
  `strategy_get_last_error`. Tracked as a
  1.7.1 priority.

- **The closed-trade cache, and the reads that still cost I/O.** The
  prefix sums described above apply to sealed rows only. The previous
  release walked an in-memory vector (`std::vector<Trade>`); the trade
  ledger keeps 64 rows resident and the rest on scratch files, with a read
  cache of closed rows in process memory in front of them. A Pine run
  allocates that cache at its first closed trade, whether or not the
  script reads trade history, because the Pine host reads each booked row.
  Which cache a run gets depends on whether a report sink is installed.
  A run with no report sink holds at most `TradeLedger::kDefaultCacheRows`
  = 65,536 rows of `TradeLedger::kLedgerEntryBytes` = 312 bytes, 20,447,232
  bytes, allocated at the smaller of that budget and the next power of two
  at or above the number of closed rows (at least 64): 19,968 bytes up to 64
  closed trades, 10,223,616 bytes at 24,238, 20,447,232 bytes above 32,768.
  A run with a report sink installed holds at most
  `TradeLedger::kSinkCacheRows` = 128 rows, 39,936 bytes, a fixed bound
  that does not depend on the number of closed trades (19,968 bytes up to
  64 closed trades, 39,936 bytes above), so that the sink run's working
  memory stays flat. `scripts/run_strategy.py` default path (no sink),
  hl2-01, 100,000 bars, n=3: peak RSS 144.9 MiB on 1.6.3 vs 125.7 MiB on
  1.7.0. A handle has no sink until its host installs one with
  `strategy_set_report_sink_v1` or `strategy_set_report_sink_fd_v1`. By
  entry point, the large cache (no sink) belongs to: the C API used
  directly, C++ hosts including the Pine host, the `runner/` command line,
  `scripts/run_strategy.py` unless `PINEFORGE_REPORT_SINK=1` is set, and
  `docker/run_json.py --profile jailed` without `--report-sink-fd`. The
  128-row cache (sink installed) belongs to: `docker/run_json.py` in its
  default, unjailed profile, which installs a temporary sink on every
  handle even when no `--report-sink` is given and is the release image's
  JSON entry point; `docker/run_json.py --profile jailed` with
  `--report-sink-fd`; `scripts/run_strategy.py` with
  `PINEFORGE_REPORT_SINK=1`; and any host that calls the two functions
  above. Which of the two the App's jailed host uses is not stated here.
  The cache stays until the next run begins or the engine is destroyed,
  and each engine holds its own, so K engines alive together hold K times
  that. A cached row serves `BacktestEngine::avg_trade_percent`,
  `avg_winning_trade_percent`, `avg_losing_trade_percent`, the
  `closed_trade_*` accessors and `get_trade` with no scratch read. Above
  the budget the cache is direct-mapped, so rows that share a slot evict
  each other and a loop over the whole history reads them from scratch
  files again on every pass: with no sink, 2 x (N - 65,536) rows per pass
  for N closed trades below 131,072, and every row from 131,072 closed
  trades on; with a sink, 2 x (N - 128) rows per pass below 256 closed
  trades, and every row from 256 on. A script that loops over its closed
  trades re-reads rows from scratch files on every pass on every
  sink-installed entry point above: the colliding rows when there are
  between 129 and 255 closed trades, and every row from 256 on; from there
  the slowdown described earlier in this section applies to it. Rows whose
  four strings together exceed 128 bytes keep their numbers cached but
  read their text from scratch files. A script that calls the accessors
  each bar then pays one scratch read per such row per call. The two
  figures cannot be changed by a user in this release:
  `NativeExecutionConsumer::begin_ready` sets the budget at every run
  begin, to 128 rows with a report sink and to 65,536 rows without, and
  installing a sink or not is the only choice. When closed rows are
  streamed (a
  report sink whose trade history is streamable), once per script bar
  `NativeExecutionConsumer::closed_rows_sealable` decodes again every row of
  the trailing block of closed rows that share the last exit time. Cohort
  lookups through `DiskResidentIdTable::find` now spill resident rows and walk
  an on-disk ordered tree, inside loops such as `cohort_exposure_for`, where
  the previous release used an `std::unordered_map`. The complexity in the
  number of rows is unchanged for closed-trade reads. A cohort lookup was
  O(1) and is now O(resident rows + log of the id population x key length)
  per call. None of the three is
  measured: this release pins no throughput bound for them. Tracked as card
  related cost item.

- **A refused begin can empty the report sink file.** A path report sink is
  opened with `O_TRUNC` when a run begins (`BacktestEngine::begin_report_sink`,
  reached from the consumer's begin before the dependency command scratch is
  provisioned). A begin that is refused after that point, for example because
  `PINEFORGE_COMMAND_SCRATCH_DIR` names a tmpfs, leaves the file at that path
  created and truncated to zero bytes, so a file from an earlier run at the
  same path is lost even though the new run was refused. Use a sink path
  whose old contents you can lose, or check the scratch directory before
  `begin`. Tracked as a 1.7.1 priority.

- **A touched dormant leg that is re-issued keeps one placement row per
  re-issue.** A script that re-issues `strategy.exit` on a leg held dormant (a
  declined-reversal pair or pair hold) of a still open origin, after the
  leg's previous stop was touched so that the re-issue arrives as a new
  instance, keeps one `PlacementSnapshot` row per such re-issue in the
  heap-resident `PlacementTable` until the position cycle ends or the origin
  closes. This is the retention rule v1.6.3 applied to unwithdrawn dormant
  legs; the growth on this pattern is not measured. An untouched re-issue
  with the same exit id replaces its row in place and does not grow. A
  strategy that never goes flat and keeps re-issuing a touched dormant leg
  therefore grows resident memory with the number of such re-issues, and it
  is tracked as a bounded retirement for this pattern
  with a RETAIN-ladder bound test that exercises an unwithdrawn dormant
  re-issue.

- **On macOS, do not use the descriptor-based report sink in 1.7.0.** In the
  post-merge macOS Debug build, the tests of `strategy_set_report_sink_fd_v1`,
  the C++ fd sink and the fd-sink NULL removal fail
  (`test_report_nonfinite_equity_cabi_fd`, `test_report_nonfinite_equity_cpp_fd`
  and `test_report_sink_fd`, ctest #982, #983 and #1014): the descriptor lent
  to the engine is not left unchanged (its status or descriptor flags differ
  afterwards, or it is closed); the cause is not yet diagnosed.
  `docker/run_json.py --report-sink-fd N` uses the same entry point; its own
  tests passed in that build. The path-based report sink and runs without a
  sink pass their tests in the same build. Also on macOS,
  `test_sink_finalize` (#1016), stdout mode of the 64 MiB stream, measures a
  peak-memory growth of 1.05 MiB against its 1 MiB flat bound (file mode
  passes). The Linux Debug build of the same run passes. Both are tracked
  for 1.7.1.

## 1.6.3 — 2026-10-23

**[1.6.3](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.3)**,
paired with [pineforge-codegen 1.6.3](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.6.3).
This patch release carries CI, release-gate and test-only changes after 1.6.2.
Nothing under `src/`, `include/`, `cmake/` or `runner/` changed between `v1.6.2`
and `v1.6.3`; under `docker/` only `run_failure_codes_diff.json` changed, which
is the run-failure code catalog diff published with the release.

- **CI runs on the GCP fleet.** The engine's CI runs on the GCP fleet
  (`pf-gcp-pr`, `pf-gcp-main`), fork-gated (#474). The pull-request wall is
  split from full-event verification (the CI split, squash of #477, #480).
- **A release needs full verify and parity green first.** The release job
  requires both before an engine release (C2, #479).
- **Test-only.** The live test matches delivery receipts by request sequence
  (request-sequence matching, #478); a session tape comment no longer names a private repository
  (#476).

## 1.6.2 — 2026-10-21

**[1.6.2](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.2)**,
paired with [pineforge-codegen 1.6.2](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.6.2).
It ships the
[1.6.2-rc.1](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.2-rc.1)
candidate (2026-10-19) plus the changes merged since it. The release publishes
a run-failure code catalog (`run_failure_codes-v1.6.2.json`) and its diffs since
`v1.6.1` and since `v1.6.2-rc.1`. The `pineforge-v1.6.2-linux-x86_64.tar.gz`
archive was built by the maintainers outside CI, from tag `v1.6.2` (commit
`dfe5f367e8935ef549ee7a8a38c1d437d1e8e42e`), because a CI runner restriction
stopped the release job's Linux x86-64 leg; SHA-256
`7f66c21750982ddcb476758bcf711b9f474a66de60bb658581ba9f0e4853019f`. Regenerate
strategy C++ with the matching codegen and relink against the matching engine
headers and archive.

- **Selected-window contract revision `1.3`, with the completeness
  proof (#412).** The engine and `docker/run_json.py --capabilities-json`
  declare `capabilities.selected_window_contract_revisions` as `["1.3"]` on a
  supported runtime and `[]` otherwise; 1.6.1 declared `1.3-parity`. The
  ownership probes were fixed so proof B reads 118/118 (#446), and the
  ownership manifest-controls test is sharded four ways so the Debug and ASan
  runs stop timing out (#445).
- **Proportional annualisation for runs shorter than a day, never null
  (short-run annualisation, #456).**
- **CI.** Linux x64 jobs run on the pf-ci-spot pool (#420) and release jobs on
  pf-ci-release (#461); `timeout-minutes` is removed (#462); the actions of
  `promote-baseline.yml` are pinned by SHA (#443); native-live and the Ubuntu
  Debug leg are pool-only required pull-request checks (#464); macOS Debug is
  deferred from pull requests (D3, #454); the pull-request tier
  excludes the slow rows on Release and kernel-only, with registration floors,
  and defers the slow verifier self-test classes (D1, #449); only
  superseded pull-request runs of the docs workflow are cancelled (#444);
  the App-token owner follows the repository owner (#439).

## 1.6.1 — 2026-10-18

**[1.6.1](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.1)**,
paired with [pineforge-codegen 1.6.1](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.6.1).
This patch release declares selected-window contract revision `1.3-parity`
rather than `1.3` until a completeness proof exists, records per-stage
`startedAt` and `seconds` in `preflight-summary.json`, and includes the API
documentation updates since 1.6.0. It ships the
[1.6.1-rc.1](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.1-rc.1)
candidate (tag commit `196592ddba0cd8f1b3d5549c96973d1816607c0e`) plus the
CI, documentation and test-only changes merged since the candidate ([#404],
[#405], [#406]); no file under `src/`, `include/`, `cmake/`, `docker/` or
`runner/` changed after `v1.6.1-rc.1`. Regenerate strategy C++ with the
matching codegen and relink against the matching engine headers and archive;
replacing the archive alone does not update a statically linked strategy
library.

- **The selected-window contract is revision `1.3-parity` ([#401]).** Since
  [#388], `docker/selected_window_report.py` (`CONTRACT_REVISIONS`) and the
  `docker/run_json.py --capabilities-json` probe declared
  `capabilities.selected_window_contract_revisions` as `["1.3"]` in 1.6.0.
  Under amendment 6 of the selected-window contract, revision `"1.3"` pairs
  only with `value_ownership` `"complete"`, and no completeness proof has run
  The probe now declares `["1.3-parity"]` when the runtime supports
  selected windows and `[]` otherwise (`value_ownership`
  `parity_with_reference`, as 1.5.0 declared): value parity with the 1.4.0
  reference on the tested cases, with the four typed value-ownership codes
  (`strategy_value_invalid`, `engine_command_value_invalid`,
  `report_result_invalid` and `report_post_execution_failed`) emitted, and no
  completeness claim. A build declaring `1.3-parity` cannot be promoted to a
  stable app pin; the app pins it only as a prerelease (`1.6.1-rc.N`), and
  only a completeness proof allows `"1.3"` again. The C layouts stay
  at ABI 4, `PF_ABI_VERSION` was still 4, the selected-window wire version stays <!-- verified HEAD -->
  1, the phase version 1 and the fingerprint/schema version 2.
- **Preflight stage timings ([#402]).** `scripts/ci_preflight.py` records `startedAt` (UTC ISO-8601) and `seconds` (monotonic duration; `null` while a stage is running) on each stage and on the top-level `preflight-summary.json` summary.
- **API documentation (`noindex` on Doxygen source listings and report-schema wording, [#398], [#400]).**
  `docs/seo_postprocess.py` adds `<meta name="robots" content="noindex">` in
  the `<head>` of raw Doxygen source listings whose file name matches
  `*_8<ext>_source.html` and whose stripped `<title>` ends with
  `"Source File"`, replacing any existing `robots` meta tag, and omits pages
  carrying a `noindex` or `none` robots directive from `sitemap.xml` while
  keeping `Allow: /` in `robots.txt` and leaving API reference pages,
  hand-written pages (including colliding explicit page ids), the landing
  page and `404.html` unchanged; `docs/build.sh --self-test-seo` and
  `docs/ci.md` cover the source-listing pass ([#398]).
  `docs/pages/report-schema.md` replaced "meaning complete value ownership
  with" by "covering value ownership through" for the 1.6.0 selected-window
  contract revision sentence before [#401] updated the page for `1.3-parity`
  ([#400]).
- **CI, documentation and test-only changes since `v1.6.1-rc.1` ([#404], [#405], [#406]).**
  - **Verifier tests run in parallel shards ([#404]).**
    `scripts/ci_preflight.py` runs `verifier-tests` (`scripts/test_ci_verify.py`)
    across parallel `unittest` subprocess shards with per-shard `TMPDIR`
    isolation via `scripts/ci_run_unittest_shards.py`
    (`scripts/ci_test_run_unittest_shards.py`).
  - **Release-candidate notes link and tag commit ([#405]).**
    The `1.6.1-rc.1` entry links its release and names its tag commit
    `196592dd`.
  - **Lower-feed timing ratio under AddressSanitizer ([#406]).**
    `tests/test_native_intrabar_lower_lookup.cpp` skips the lower-feed timing
    ratio only under AddressSanitizer; release and debug builds keep the
    `ratio < kShapeBound` check.
- **HPO.** Pair with the matching `pineforge-codegen 1.6.1` and `pineforge-hpo`
  1.6.1 (`pineforge-hpo` 0.13.2 pinned `pineforge-codegen <1.4`, and 0.14.0 added
  support for codegen 1.4 and 1.5).

## 1.6.1-rc.1 — 2026-10-17

**[1.6.1-rc.1](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.1-rc.1)**,
tag commit `196592ddba0cd8f1b3d5549c96973d1816607c0e`, paired with pineforge-codegen's release candidate.
This first candidate for 1.6.1 declares selected-window contract revision
`1.3-parity` rather than `1.3` until a completeness proof exists ([#401]),
records per-stage `startedAt` and `seconds` in `preflight-summary.json`
([#402]), and includes the API documentation updates since 1.6.0 ([#398],
[#400]). The changes below are since 1.6.0. Regenerate strategy C++ with the
matching codegen release candidate and relink against the matching engine
headers and archive; replacing the archive alone does not update a statically
linked strategy library.

- **The selected-window contract is revision `1.3-parity` ([#401]).** Since
  [#388], `docker/selected_window_report.py` (`CONTRACT_REVISIONS`) and the
  `docker/run_json.py --capabilities-json` probe declared
  `capabilities.selected_window_contract_revisions` as `["1.3"]` in 1.6.0.
  Under amendment 6 of the selected-window contract, revision `"1.3"` pairs
  only with `value_ownership` `"complete"`, and no completeness proof has run
  The probe now declares `["1.3-parity"]` when the runtime supports
  selected windows and `[]` otherwise (`value_ownership`
  `parity_with_reference`, as 1.5.0 declared): value parity with the 1.4.0
  reference on the tested cases, with the four typed value-ownership codes
  (`strategy_value_invalid`, `engine_command_value_invalid`,
  `report_result_invalid` and `report_post_execution_failed`) emitted, and no
  completeness claim. A build declaring `1.3-parity` cannot be promoted to a
  stable app pin; the app pins it only as a prerelease (`1.6.1-rc.N`), and
  only a completeness proof allows `"1.3"` again. The C layouts stay
  at ABI 4, `PF_ABI_VERSION` was still 4, the selected-window wire version stays <!-- verified HEAD -->
  1, the phase version 1 and the fingerprint/schema version 2.
- **Preflight stage timings ([#402]).** `scripts/ci_preflight.py` records `startedAt` (UTC ISO-8601) and `seconds` (monotonic duration; `null` while a stage is running) on each stage and on the top-level `preflight-summary.json` summary.
- **API documentation (`noindex` on Doxygen source listings and report-schema wording, [#398], [#400]).**
  `docs/seo_postprocess.py` adds `<meta name="robots" content="noindex">` in
  the `<head>` of raw Doxygen source listings whose file name matches
  `*_8<ext>_source.html` and whose stripped `<title>` ends with
  `"Source File"`, replacing any existing `robots` meta tag, and omits pages
  carrying a `noindex` or `none` robots directive from `sitemap.xml` while
  keeping `Allow: /` in `robots.txt` and leaving API reference pages,
  hand-written pages (including colliding explicit page ids), the landing
  page and `404.html` unchanged; `docs/build.sh --self-test-seo` and
  `docs/ci.md` cover the source-listing pass ([#398]).
  `docs/pages/report-schema.md` replaced "meaning complete value ownership
  with" by "covering value ownership through" for the 1.6.0 selected-window
  contract revision sentence before [#401] updated the page for `1.3-parity`
  ([#400]).

[#398]: https://github.com/pineforge-4pass/pineforge-engine/pull/398
[#400]: https://github.com/pineforge-4pass/pineforge-engine/pull/400
[#401]: https://github.com/pineforge-4pass/pineforge-engine/pull/401
[#402]: https://github.com/pineforge-4pass/pineforge-engine/pull/402
[#404]: https://github.com/pineforge-4pass/pineforge-engine/pull/404
[#405]: https://github.com/pineforge-4pass/pineforge-engine/pull/405
[#406]: https://github.com/pineforge-4pass/pineforge-engine/pull/406

## 1.6.0 — 2026-10-17

**[1.6.0](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.0)**,
paired with [pineforge-codegen 1.6.0](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.6.0).
This minor release extends typed failures from source values through engine
arithmetic and report production. It ships the
[1.6.0-rc.1](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.0-rc.1)
candidate (`04607c191b9f149dd7bbac05996c58f7988aacb5`, with [#388] merged
before that tag) plus the documentation and test-only changes merged since the
candidate ([#390], [#393], [#394], [#395], [#396], [#397]); no code or
harness file under `src/`, `include/`, `cmake/`, `docker/` or `runner/`
changed after `v1.6.0-rc.1` (these notes reword `docker/README.md` only). Regenerate strategy C++ with the matching codegen and relink
against the matching engine headers and archive; replacing the archive alone
does not update a statically linked strategy library.

- **The selected-window contract is revision 1.3 ([#388]).** The
  `docker/run_json.py --capabilities-json` probe declares
  `capabilities.selected_window_contract_revisions` as `["1.3"]` when the
  runtime supports selected windows and `[]` otherwise. This revision covers
  value ownership through `strategy_value_invalid`,
  `engine_command_value_invalid`, `report_result_invalid` and
  `report_post_execution_failed`. The selected-window wire version stays 1,
  the phase version 1 and the fingerprint/schema version 2.
- **Invalid values receive typed failures ([#388]).** Source entry, exit,
  order, cancel, risk and declaration/margin paths check actionable text,
  levels and quantities through typed codes. Invalid derived sizing, margin,
  fee/commission, slippage, relative-price, risk threshold/equity and
  settlement arithmetic fails closed as `engine_command_value_invalid`.
  Native settlement guards refuse an invalid closed row.
- **Trade and summary doubles must be finite ([#384], [#388]).** In ordinary
  and selected-window runs, a non-finite trade or summary double fails with
  `report_result_invalid`, `field` naming `trades.<leaf>` or
  `summary.<leaf>` and `reason` equal to `nonfinite`. Every report writer
  enforces JSON, so the document carries no bare `NaN` or `Infinity` token.
  After an acknowledged execution boundary, a writer fault stays
  `report_post_execution_failed` with `phase: serialization`; without
  `--run-phase-fd` in ordinary mode, a non-finite value elsewhere in the report
  document fails with `report_result_invalid`, `field: report.document` and
  `reason: nonfinite`. Other encoder `ValueError`s in unphased runs, and
  encoder refusals in the capabilities and `--validate-window-only` documents,
  keep `harness_internal_error` ([#384]). Metrics, the equity curve and
  recorded outputs keep their existing handling; a non-finite metric stays
  `null`.
- **Retained refusals and diagnostic gaps ([#388]).** Native arming overflow
  of `relative_price.level` retains its typed `NonrepresentableQuantity`
  refusal, and the retained settlement row guards still use
  `engine_invariant`. The pinned signal-time rejection keeps precedence.
  An unknown `commission_type` integer still becomes `Percent`, and the
  generated legacy `strategy_set_override` export can lose a carried reason.
- **Limits of the value-ownership proof ([#388], [#396], [#397]).** Eight
  changed report tests pass on both engine main and the candidate and provide
  no fail-before evidence; they have no advance preservation/control
  declaration. They cover post-boundary `out_of_memory` as reason
  `resource`, post-boundary `engine_unclassified_error` as reason
  `exception`, a missing observer acknowledgement stopping before report
  access, and a results-digest request refused before execution, each in
  ordinary and selected-window mode. Evidence for those behaviors rests on
  passing checks, the sweep and parity.
  Of 163 mutant pairings, 160 were killed by an assertion in the paired test.
  Two were detected by errors rather than assertions and are not counted as
  kills.
  `quantity_defined_fallback_becomes_error` in
  `test_value_admission_arith`: the test process aborted.
  `06-stream-half-report-to-stdout` in
  `test_encoder_failure_after_report_chunks[exception-selected]`: the test
  body's JSON decode of the child output raised.
  The one survivor, `d6_13_slippage_evaluation_order`, was closed in this release:
  the new row `d6_13_current_slippage_bits` passes on the head and fails under
  the mutant.
  All 163 restored trees pass, and all 10 settlement pairings were killed.
  The two follow-ups planned before the 1.6.0 final to make the two
  error-detected tests fail by an assertion landed after `v1.6.0-rc.1`
  ([#396], [#397], each checked against its own deliberate bug), described
  below; the figures above are the candidate's.
  The proof does not close every
  word-composition or census gap: four mutant rows and an equivalent mutant
  remain uncovered.
- **The C API documentation uses the shared PineForge favicon ([#355]).**
  The documentation selects the canonical icon through Doxygen's
  `PROJECT_ICON` setting.
- **Tests, CI and benchmarks.** More test sources move from the public tree to
  private fixtures; rows that need them register SKIP placeholders when absent,
  and these source moves do not affect the release-built assets ([#375],
  [#386]). The rewritten public tests keep their intent, registration and
  pinned assertions ([#382]). Corpus
  updates keep the default validation sweep's scope and the baseline digests;
  corpus regeneration is pinned to codegen 1.5.0 ([#376], [#377]). Corpus
  probe directories that need non-public inputs are removed; the default
  validation sweep never included them and the baseline digests stay unchanged
  ([#376]). CI removes stage and subprocess deadlines and native-live test wait
  bounds; a stop at the platform job maximum is labelled `HANG (re-run)` and
  the check fails. Two registered rows retain a 600-second wait and a 5-second
  read bound ([#378]). The native-live service test's cleanup no longer has a
  kill fallback ([#378]).
- **Removed command-line options ([#378]).** `scripts/ci_verify.py` removes
  `--test-timeout`, `--ctest-timeout`, their config fields and the summary
  fields `testTimeoutSeconds` and `ctestTimeoutSeconds` ([#378]).
- **Benchmark comparison and quiet gate.** Benchmarks describe the closed
  strategies as held-out private strategies, not redistributed ([#385]). The
  external comparison harness is optional: without it the comparison leg is
  skipped and a run leaves committed speed results intact ([#383]). The
  external comparison harness and the 2026-09-29 load-time table leave this
  repository; the optional leg requires a supplied harness directory, and speed
  reports without its timings omit that comparison's columns and rows ([#383]).
  Without `ps`, the busy count is `unknown (ps absent)` and timing figures are
  labelled `quiet-unverified`; those figures are not performance evidence and
  do not replace committed speed results ([#387]). Without `ps`, a benchmark
  run proceeds with an unknown busy count; `QUIET_LOAD_MAX` then uses load
  average alone and remains bounded by `QUIET_WAIT_S` ([#387]).
- **Documentation and test-only changes since `v1.6.0-rc.1` ([#390], [#393], [#394], [#395], [#396], [#397]).**
  - **API documentation theme, canonical URLs, `robots.txt`, `sitemap.xml` and version label ([#390], [#394]).**
    The Doxygen footer links `https://pineforge.dev` in both footer branches,
    `docs/_theme/404.html` and `docs/_theme/robots.txt` are copied to the site
    root through `HTML_EXTRA_FILES` in `docs/Doxyfile`, and
    `docs/_theme/header.html` uses per-page title descriptions ([#390], [#394]).
    `docs/seo_postprocess.py` runs after Doxygen in `docs/build.sh` to add one
    `rel="canonical"` link per top-level page (`https://cdocs.pineforge.dev/<page>`,
    the landing page as the site root), rewrite relative `.html` page links
    (`index.html` to `./`, anchors preserved), set one meta description per
    page, and generate `sitemap.xml` from the built top-level pages excluding
    `404.html`. `docs/build.sh` sets the site version label to the tag name
    only for a clean checkout of an exact tag and to `unreleased` otherwise.
    The `.github/workflows/docs.yml` build job runs
    `bash docs/build.sh --self-test-seo` before building the site, and
    `scripts/ci_docs_only.py` (`PROOF_READS`), `scripts/test_ci_docs_only.py`
    and `docs/ci.md` list `docs/seo_postprocess.py` among the five
    documentation-build inputs excluded from docs-only CI skips ([#394]).
  - **Release-candidate notes, README apex link and 1.5.0 notes additions ([#393]).**
    Added the `1.6.0-rc.1` changelog entry, updated the `README.md` header
    link from `https://www.pineforge.dev` to `https://pineforge.dev`, and added
    *Additions to the 1.5.0 notes* in `CHANGELOG.md` for the opt-in
    selected-window mode ([#363]) and `_typed_failure` in `docker/run_json.py`.
  - **Value-failure raise sites on the run-failure-codes page ([#395]).**
    `docs/pages/run-failure-codes.md` lists fifteen of the 24 selected-window
    and report-contract codes as having a raise site in this tree:
    `strategy_value_invalid` in the C++ source layer,
    `engine_command_value_invalid` in the engine kernel, native engine and Pine
    adapter, and `report_result_invalid` in `docker/run_json.py`, alongside the
    twelve `docker/` wrapper codes, leaving nine codes with no producer in this
    tree.
  - **Assertion on the quantity-grid overflow fallback ([#396]).**
    In `tests/test_value_admission_arith.cpp`,
    `quantity_infinite_intermediate_fallback` places a cash-typed entry (`cash`
    `1e308`, `price` `2`, `grid` `0.001`) through `strategy_entry`, catches a
    thrown failure as a failed `CHECK` rather than terminating through a
    `noexcept` boundary, and asserts the admitted contracts equal `cash / price`
    bit for bit; the explicit fixed-quantity overflow check stays in
    `quantity_explicit_overflow_fallback` when the cash row records no failure.
  - **Assertion that a failed report writes one whole JSON document on stdout ([#397]).**
    In `tests/test_run_json_post_execution.py`, `assert_failure` requires the
    owned stdout to be one JSON-object line (turning a JSON decode error into
    an `AssertionError` naming the prefix and length), and
    `test_encoder_failure_after_report_chunks` asserts from the recorded fault
    prefix that no report chunk reached stdout and that `stdout.write` was
    called once.
- **HPO.** Pair with the matching `pineforge-codegen 1.6.0` and `pineforge-hpo`
  1.6.0 (`pineforge-hpo` 0.13.2 pinned `pineforge-codegen <1.4`, and 0.14.0 added
  support for codegen 1.4 and 1.5).

[#390]: https://github.com/pineforge-4pass/pineforge-engine/pull/390
[#393]: https://github.com/pineforge-4pass/pineforge-engine/pull/393
[#394]: https://github.com/pineforge-4pass/pineforge-engine/pull/394
[#395]: https://github.com/pineforge-4pass/pineforge-engine/pull/395
[#396]: https://github.com/pineforge-4pass/pineforge-engine/pull/396
[#397]: https://github.com/pineforge-4pass/pineforge-engine/pull/397

## 1.6.0-rc.1 — 2026-10-14

**[1.6.0-rc.1](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.6.0-rc.1)**,
tag commit `04607c191b9f149dd7bbac05996c58f7988aacb5`, paired with pineforge-codegen's release candidate.
This first candidate for 1.6.0 extends typed failures from source values
through engine arithmetic and report production. The changes below are since
1.5.0, with [#388] merged before the tag. Regenerate strategy C++ with the
matching codegen release candidate and relink against the matching engine
headers and archive; replacing the archive alone does not update a statically
linked strategy library.

- **The selected-window contract is revision 1.3 ([#388]).** The
  `docker/run_json.py --capabilities-json` probe declares
  `capabilities.selected_window_contract_revisions` as `["1.3"]` when the
  runtime supports selected windows and `[]` otherwise. This revision covers
  value ownership through `strategy_value_invalid`,
  `engine_command_value_invalid`, `report_result_invalid` and
  `report_post_execution_failed`. The selected-window wire version stays 1,
  the phase version 1 and the fingerprint/schema version 2.
- **Invalid values receive typed failures ([#388]).** Source entry, exit,
  order, cancel, risk and declaration/margin paths check actionable text,
  levels and quantities through typed codes. Invalid derived sizing, margin,
  fee/commission, slippage, relative-price, risk threshold/equity and
  settlement arithmetic fails closed as `engine_command_value_invalid`.
  Native settlement guards refuse an invalid closed row.
- **Trade and summary doubles must be finite ([#384], [#388]).** In ordinary
  and selected-window runs, a non-finite trade or summary double fails with
  `report_result_invalid`, `field` naming `trades.<leaf>` or
  `summary.<leaf>` and `reason` equal to `nonfinite`. Every report writer
  enforces JSON, so the document carries no bare `NaN` or `Infinity` token.
  After an acknowledged execution boundary, a writer fault stays
  `report_post_execution_failed` with `phase: serialization`; without
  `--run-phase-fd` in ordinary mode, a non-finite value elsewhere in the report
  document fails with `report_result_invalid`, `field: report.document` and
  `reason: nonfinite`. Other encoder `ValueError`s in unphased runs, and
  encoder refusals in the capabilities and `--validate-window-only` documents,
  keep `harness_internal_error` ([#384]). Metrics, the equity curve and
  recorded outputs keep their existing handling; a non-finite metric stays
  `null`.
- **Retained refusals and diagnostic gaps ([#388]).** Native arming overflow
  of `relative_price.level` retains its typed `NonrepresentableQuantity`
  refusal, and the retained settlement row guards still use
  `engine_invariant`. The pinned signal-time rejection keeps precedence.
  An unknown `commission_type` integer still becomes `Percent`, and the
  generated legacy `strategy_set_override` export can lose a carried reason.
- **Limits of the value-ownership proof ([#388]).** Eight changed report
  tests pass on both engine main and this candidate and provide no
  fail-before evidence; they have no advance preservation/control
  declaration. They cover post-boundary `out_of_memory` as reason
  `resource`, post-boundary `engine_unclassified_error` as reason
  `exception`, a missing observer acknowledgement stopping before report
  access, and a results-digest request refused before execution, each in
  ordinary and selected-window mode. Evidence for those behaviors rests on
  passing checks, the sweep and parity.
  Of 163 mutant pairings, 160 were killed by an assertion in the paired test.
  Two were detected by errors rather than assertions and are not counted as
  kills.
  `quantity_defined_fallback_becomes_error` in
  `test_value_admission_arith`: the test process aborted.
  `06-stream-half-report-to-stdout` in
  `test_encoder_failure_after_report_chunks[exception-selected]`: the test
  body's JSON decode of the child output raised.
  The one survivor, `d6_13_slippage_evaluation_order`, was closed in this release:
  the new row `d6_13_current_slippage_bits` passes on the head and fails under
  the mutant.
  All 163 restored trees pass, and all 10 settlement pairings were killed.
  Two follow-ups are planned before the 1.6.0 final to make the two
  error-detected tests fail by an assertion.
  The proof does not close every
  word-composition or census gap: four mutant rows and an equivalent mutant
  remain uncovered.
- **The C API documentation uses the shared PineForge favicon ([#355]).**
  The documentation selects the canonical icon through Doxygen's
  `PROJECT_ICON` setting.
- **Tests, CI and benchmarks.** More test sources move from the public tree to
  private fixtures; rows that need them register SKIP placeholders when absent,
  and these source moves do not affect the release-built assets ([#375],
  [#386]). The rewritten public tests keep their intent, registration and
  pinned assertions ([#382]). Corpus
  updates keep the default validation sweep's scope and the baseline digests;
  corpus regeneration is pinned to codegen 1.5.0 ([#376], [#377]). Corpus
  probe directories that need non-public inputs are removed; the default
  validation sweep never included them and the baseline digests stay unchanged
  ([#376]). CI removes stage and subprocess deadlines and native-live test wait
  bounds; a stop at the platform job maximum is labelled `HANG (re-run)` and
  the check fails. Two registered rows retain a 600-second wait and a 5-second
  read bound ([#378]). The native-live service test's cleanup no longer has a
  kill fallback ([#378]).
- **Removed command-line options ([#378]).** `scripts/ci_verify.py` removes
  `--test-timeout`, `--ctest-timeout`, their config fields and the summary
  fields `testTimeoutSeconds` and `ctestTimeoutSeconds` ([#378]).
- **Benchmark comparison and quiet gate.** Benchmarks describe the closed
  strategies as held-out private strategies, not redistributed ([#385]). The
  external comparison harness is optional: without it the comparison leg is
  skipped and a run leaves committed speed results intact ([#383]). The
  external comparison harness and the 2026-09-29 load-time table leave this
  repository; the optional leg requires a supplied harness directory, and speed
  reports without its timings omit that comparison's columns and rows ([#383]).
  Without `ps`, the busy count is `unknown (ps absent)` and timing figures are
  labelled `quiet-unverified`; those figures are not performance evidence and
  do not replace committed speed results ([#387]). Without `ps`, a benchmark
  run proceeds with an unknown busy count; `QUIET_LOAD_MAX` then uses load
  average alone and remains bounded by `QUIET_WAIT_S` ([#387]).

[#375]: https://github.com/pineforge-4pass/pineforge-engine/pull/375
[#376]: https://github.com/pineforge-4pass/pineforge-engine/pull/376
[#377]: https://github.com/pineforge-4pass/pineforge-engine/pull/377
[#355]: https://github.com/pineforge-4pass/pineforge-engine/pull/355
[#378]: https://github.com/pineforge-4pass/pineforge-engine/pull/378
[#384]: https://github.com/pineforge-4pass/pineforge-engine/pull/384
[#382]: https://github.com/pineforge-4pass/pineforge-engine/pull/382
[#385]: https://github.com/pineforge-4pass/pineforge-engine/pull/385
[#383]: https://github.com/pineforge-4pass/pineforge-engine/pull/383
[#386]: https://github.com/pineforge-4pass/pineforge-engine/pull/386
[#387]: https://github.com/pineforge-4pass/pineforge-engine/pull/387
[#388]: https://github.com/pineforge-4pass/pineforge-engine/pull/388

## 1.5.0 — 2026-10-12

**[1.5.0](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.5.0)**,
paired with [pineforge-codegen 1.5.0](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.5.0).
This minor release adds recorded outputs and the call-scoped report rule
below, and moves the engine's test inputs and strategy scripts out of this
repository. Regenerate strategy C++ with the matching codegen and relink
against the matching engine headers and archive; replacing the archive alone
does not update a statically linked strategy library.

- **Recorded outputs.** A module can record what it computes on each bar
  besides its trades: doubles in named slots per bar, doubles kept once per
  run, and events with an optional message, one row per bar the module
  publishes (`docs/outputs.md`). A generated module or a C++ host writes them
  through new protected `BacktestEngine` members (`declare_outputs`,
  `output_run_begin`, `output_bar`, `output_value`, `output_event`,
  `output_constant`); a caller reads them through nine new runtime exports of
  `pineforge.h`, group `pf_outputs` (`strategy_outputs_set_enabled`, the
  `strategy_outputs_*` readers, the size-prefixed `pf_output_event_v1_t`),
  present in every module built on this engine, and a recording module adds
  `strategy_outputs_api_version`, `strategy_outputs_manifest` and
  `strategy_signal_safety_receipt`. `docker/run_json.py --outputs` writes the
  record as the report's `outputs` block. Every refusal carries a run-failure
  code: the new `outputs_rejected` (reasons `not_declared`, `run_in_progress`,
  `recalculated_after_clear`), the new `outputs_limit` (reasons
  `too_many_events`, `too_many_rows`), `strategy_library_incompatible` with the
  new reasons `outputs_api_mismatch` and `outputs_manifest_invalid`, and
  `engine_invariant` for a broken recorder precondition (all additions to
  `docker/run_failure_codes.json`). Recording is off until a caller
  turns it on, and nothing a run computes depends on it: trades, reports,
  metrics and every hash are byte-identical, `pf_report_t` and every existing
  symbol are unchanged, and `PF_ABI_VERSION` was still 4. The new members enter <!-- verified HEAD -->
  `engine_script_run_v19` without an epoch; a C++ object compiled against an
  earlier v19 header is rebuilt with the library.
- **A run's report belongs to the call that began it ([#361]).** Once a call
  reaches the engine, its batch report belongs to that call's attempt. A call
  the engine refuses before it begins a run (a begin outside `Ready`, a refused
  bar array or run option, a calendar or timezone refusal, a begin over a live
  stream) now gets the empty report (every array `NULL`, every count 0) instead
  of the rows the handle kept from an earlier call, and
  `strategy_native_run_v1` answers it `PF_NATIVE_E_RUN_FAILED`, never
  `PF_NATIVE_OK`; the reason stays in `strategy_get_last_error`. The C entry's
  `PF_NATIVE_E_HANDLE` and `PF_NATIVE_E_ARGUMENT` checks, and native-module
  argument preflight, still return before the engine runs and leave caller
  output untouched. A run that began and then failed still publishes its
  partial report, and `strategy_stream_fill_report`, the explicit stream
  snapshot, still returns a live stream's rows, even after a batch call was
  refused over the stream. The gate is the engine's own report reader,
  `BacktestEngine::fill_report`, so the C and native-module entry points and
  the generated `run_backtest` / `run_backtest_full` wrappers all obey it, with
  no change to emitted source.
- **The test inputs and strategy scripts moved to a private repository.** The
  engine's non-public test inputs — price series, strategy scripts and the
  sources generated from them, and some test programs — are no longer in this
  repository; the maintainers keep them in a private repository. A test that
  needs one skips, naming the missing file with the pinned message
  `SKIP private fixtures not present:` followed by that file's path, so a tree
  without them still configures and runs the rest of the suite.
- **LEGAL.md, "Data not distributed".** LEGAL.md now carries a *Data not
  distributed* section — pointed to from its submodule paragraph — recording
  that some test inputs are not distributed in this repository or in its
  submodules, and that the engine does not depend on them: it builds without
  them, and the public corpus and the kernel suites run without them.
- **A private-fixture overlay for the maintainers' verification.** With the
  private inputs overlaid back into the tree — signalled by
  `PINEFORGE_PRIVATE_FIXTURES` — the verification requires every pinned row to
  run: a row that skips there fails the run. Without the overlay, those rows
  skip in public runs and the row floors account for them.
- **A new installed header, `<pineforge/native_calc_point.hpp>`.** It holds the
  plain-data vocabulary of the calculation points of a driving-event schedule:
  the driving-event kinds (`EventKind`, `Event`), the cadence bits an instance
  computes on, and the phase and finality of one planned calculation. The
  headers install with the others (CMakeLists.txt, the `install(DIRECTORY
  include/pineforge ...)` rule); it is part of the native C++ host surface.
- **HPO.** pineforge-hpo 0.13.2 pins pineforge-codegen <1.4; HPO support for codegen 1.4 and 1.5 (enum options as Enum.member tags) comes in pineforge-hpo 0.14.0.

### Additions to the 1.5.0 notes

Both changes below shipped in 1.5.0 and were missing from the notes above.

- **Selected-window backtests (opt-in).** A run can evaluate retained bars
  from before the requested window to initialize strategy state, then report
  only the activity inside the window ([#363]). The last pre-roll evaluation
  may produce an order that fills at the first bar of the window, never
  earlier. The selected report starts flat at initial capital, carries a
  separate anchor and reports retained, pre-roll and window bar counts
  separately. Request it in `docker/run_json.py` with
  `--report-policy selected-window/v1`, `--window-start-ms`, `--window-end-ms`,
  `--preroll-bars` and `--fed-start-ms`, with explicit `--input-tf` and
  `--script-tf`; `--validate-window-only` ends after validation with no
  strategy run. With the mode off, every existing output is unchanged. This
  is a development-only parity candidate: it advertises the selected-window
  contract revision `1.3-parity` only, makes no claim of complete
  value-ownership coverage, and cannot be promoted to stable.
- **Typed failures from the selected-window helpers.** In
  `docker/run_json.py`, `_typed_failure` maps exceptions with the class names
  `SelectedWindowError`, `InventoryAdmissionError`, `PlanBridgeError`,
  `ObserverBindingError` or `PhaseTransportError` to a `RunFailure` carrying
  that helper module's own stable code, message and code arguments, provided
  the code has valid syntax. Any other exception is not mapped by it.

[#361]: https://github.com/pineforge-4pass/pineforge-engine/pull/361
[#363]: https://github.com/pineforge-4pass/pineforge-engine/pull/363

## 1.4.0 — 2026-10-08

**[1.4.0](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/v1.4.0)**,
paired with [pineforge-codegen 1.4.0](https://github.com/pineforge-4pass/pineforge-codegen-oss/releases/tag/v1.4.0).
The pre-tag behavior candidate paired engine `b3192bfc` with codegen
`bfc4ddce`; its version files still named 1.3.0 when the samples were built.
This minor release adds run-failure codes, typed report provenance
and the Pine adapter and live-runner corrections below. Regenerate strategy
C++ with the matching codegen and relink against the matching engine headers
and archive; replacing the archive alone does not update a statically linked
strategy library.

The C header adds `strategy_get_last_error_code` and
`strategy_get_last_error_args`, behind `PINEFORGE_HAS_RUN_FAILURE_CODES_V1`.
No existing C signature, struct layout or enumerator changes:
`PF_ABI_VERSION` was still 4 and `PF_CAPABILITIES_API_VERSION` stays 1. <!-- verified HEAD -->
The native C header and frozen header fixtures are unchanged. The script
epoch stays `engine_script_run_v19`; *State hashes* below describes the
recipe additions. *Report keys and provenance* describes the JSON changes
that consumers must handle.

The 1.4.0 facts map to baseline
`pineforge-parity-baseline-20261007-engine-b3192bfc`: its recorded grading
outcomes are **<!-- pf:releases[1.4.0].scoreboard.excellent|int -->7,983<!-- /pf -->
excellent / <!-- pf:releases[1.4.0].scoreboard.strong|int -->6<!-- /pf --> strong**
on <!-- pf:releases[1.4.0].scoreboard.graded|int -->7,989<!-- /pf --> graded probes,
with <!-- pf:releases[1.4.0].scoreboard.belowStrong|int -->0<!-- /pf --> below strong
and <!-- pf:releases[1.4.0].scoreboard.engineErrors|int -->0<!-- /pf --> engine errors.
These are the recorded population outcomes, not a claim that every internal
attempt succeeded or that every supported configuration was measured.

### Changes since 1.3.0

| Request | Change and measured scope |
|---|---|
| [#346] | Adds routing, service and retirement-cursor regression coverage in seven test/documentation files. It changes no production behavior; the final release-pair comparison grades all 7,989 probes. |
| [#349] | Reduces symbol-feed copies per strategy handle. Ownership checks preserve trades and hashes while measuring copy bounds; the comparison records no grade change on the 7,989 graded probes. This is a memory/ownership change, with no new throughput claim. |
| [#350] | Corrects the exit behaviors explained under *Pine adapter corrections* below. Recorded synthetic examples establish those fixes; the population comparison records no grade change on the 7,989 graded probes. That result does not imply unchanged trades. |
| [#351] | Adds coded failures and the checked-settings path described below. The paired engine/codegen comparison records no grade change on the 7,989 graded probes; failure checks cover empty `runtime.error` and checked-setting refusals. |
| [#352] | Corrects the same-bar location of covered forced fills, as described below. Its population comparison moves one graded probe from strong to excellent and none down. Ten zero-commission examples match fill fields; five trades retain known favorable/adverse excursion differences. The forward stream still refuses `calc_on_order_fills`. |
| [#353] | Uses chart-timeframe input in `pineforge-live` and drains the final webhook delivery. Native/live checks cover this change; the batch grades do not certify real broker fills. |
| [#354] | Separates native CI profiles and makes verification from a clean build reproducible. The final behavior candidate passed all eight required verification steps; these are verification changes, not a trading improvement. |
| [#357] | Preserves certified scalar types and explicit unresolved provenance. Its comparison records no grade change on the 7,989 graded probes. Separate pre-release checks compare input provenance in 1,523 cases and find no newly incorrect or newly unresolved values among those previously resolved uniquely and correctly. |

### Symbol-feed ownership

- **Fewer copies of another symbol's feed (memory only, [#349]).** A Pine strategy
  that reads another symbol through `request.security` held up to five copies
  of every installed feed (`strategy_set_symbol_feed`) while a run was set up
  and four for the rest of the run: the host's store, two staged
  configurations, the projected run spec and the kernel's own copies of it
  (one of them never read). A handle now holds one: a configure the kernel
  applies takes the installed bars, closes and column values into its run spec
  (moved, not copied) and the host reads them there, keeping each feed's
  symbol, timeframe and column names; a door (`strategy_set_symbol_*`,
  `strategy_set_recorded_series`) or a later run of the same handle copies
  them back first, so such a handle holds two until its next configure.
  Staging carries each feed's key and sizes only
  (`StagedConfiguration::instrument_feeds` in
  `pineforge/source/pine_adapter.hpp` is now a list of
  `StagedInstrumentFeed`), the kernel moves its spec into the run and out of
  it instead of copying it and keeps no unread copy, and installing a feed no
  longer copies it to judge it. At 56 bytes per bar, a year of one-minute bars
  is 29.4 MB per feed per copy. This ownership request alone does not change
  what a run computes: trades, reports, metrics and state hashes are
  byte-identical with and without #349, and the C ABI, the layout versions
  and the hash domains are unchanged. Other 1.4.0 changes can change trades,
  reports and hashes, as the sections below describe.

### Pine adapter corrections that can change trades ([#350], [#352])

Strategies that use these corrected paths can produce different trades
than under 1.3.0, including different fill times, prices or quantities, and
different report metrics and state-hash values. Re-run an affected strategy
before relying on its 1.3.0 results. The covered behaviors are:

- **An exit placed before any entry exists ([#350]).** Without
  `calc_on_order_fills`, a `strategy.exit` without `from_entry`, called while
  flat with no entry order working, is now treated as void for a subsequent
  market opening. Its working legs are withdrawn at that fill and do not
  bind to the new lot; 1.3.0 could let that earlier exit affect the opening.
  An exit called while an entry order is already working retains its binding
  behavior. A stop or limit entry filling first keeps the previous handling;
  that case and fill recalculation are outside this correction's evidence.
- **Competing orders during fill recalculation ([#350]).** A stop or limit
  leg of `strategy.exit` created during `calc_on_order_fills` keeps the
  trigger level installed by the exit call even when other orders compete
  beside it. The former competing-order rule shifted a level it classified
  as off-grid outward by half a tick, which could postpone a touched exit
  until a later bar or re-issue. That extra shift is removed. The recorded
  examples cover absolute and relative stop/limit legs, touched and crossed
  levels on or off the tick grid, and multiple entry/exit order combinations;
  this is not a change to every order kind or every half-tick rule.
- **Relative exits over pyramided entries ([#350]).** A held position with
  multiple `strategy.entry` lots can now receive one bracket per entry from
  a `strategy.exit` without `from_entry`, with positive relative `profit`
  and/or `loss` distances measured from each entry's fill price. Previously
  one exit was repriced from the position's average price. Each bracket
  closes that entry's quantity, while fills close the oldest lots first
  (FIFO); an entry filling after the call receives its bracket at its fill.
  This path uses the chart bars without magnifier intrabars, a positive
  tick size and FIFO, with both `calc_on_order_fills` and
  `process_orders_on_close` off. It excludes absolute limit/stop levels,
  trails, explicit quantities, partial `qty_percent` and named OCA groups.
  Other configurations retain the existing whole-position exit path. The
  retained fill-recalculation examples are outside this rule and include
  known divergences from TradingView.
- **The price-path location of forced fills ([#352]).** On an unmagnified
  chart path, a covered fill forced during `calc_on_order_fills` on the
  order's placement bar is now located at its corresponding price point on
  that bar. Previously the location test used the booked price, including
  slippage, which could put a same-bar cascade at the wrong point. Slippage
  still changes the booked price. The new location is used only while the
  forced price still exactly matches the recorded target's rounded tick plus or
  minus slippage. Magnified paths, repriced forced orders, later-bar fills
  and resting non-forced orders retain their previous location tests.
  Priced entries, `strategy.exit` legs and `strategy.order` do not record this
  target. The ten zero-commission examples match fill time, type, price,
  quantity and net PnL. Nine exercise cascades after a one-unit long margin
  call; the tenth checks an initial entry that is not admitted. Five trades
  retain known favorable/adverse excursion differences. The forward stream
  still refuses `calc_on_order_fills`.

On the measured population of 7,989 graded probes, #350 recorded no grade
change, #352 moved one probe from strong to excellent with none down, and
the later #357 comparison recorded no grade change. Those are grading
results on that population, not cross-version trade or hash identity.

### Run-failure codes ([#351])

- **Every run failure carries a stable code.** `<pineforge/pineforge.h>`
  declares `strategy_get_last_error_code()` and
  `strategy_get_last_error_args()` beside `strategy_get_last_error()`, behind
  the probe `PINEFORGE_HAS_RUN_FAILURE_CODES_V1`. The code is lower snake_case
  from a closed vocabulary, `""` exactly when the most recent run or setter
  recorded no failure; the arguments are one canonical JSON object (`"{}"`
  without arguments). The English of every existing engine failure is
  unchanged byte for byte. A code is chosen where the failure is raised and never read from
  the text, so a script's `runtime.error` always reads
  `strategy_runtime_error`, whatever English it copies; an argument is never a
  value the script computed while it ran. Both getters are additive runtime
  exports that every strategy library links, so `PF_ABI_VERSION` was still 4; a <!-- verified HEAD -->
  harness looks them up with `dlsym` (Python: `hasattr`), and a library built
  against an earlier runtime lacks them.
  [Run-failure codes](docs/pages/run-failure-codes.md) lists every code, its
  class, its retry flag and its arguments, and the rules.
- **The vocabulary is published, and each release says what changed.** The
  catalog is `docker/run_failure_codes.json` (schema
  `pineforge-run-failure-catalog/v1`); the engine's `RunFailureCode` enum and
  its registry are generated from it. A code is never removed, renamed or
  reused: one that is retired stays, deprecated, with its replacement. Each
  GitHub release attaches the catalog as `run_failure_codes-<tag>.json` and
  its changes since the release its notes start at as
  `run_failure_codes_diff-<tag>.json` (schema
  `pineforge-run-failure-catalog-diff/v1`): for a final release that is the
  previous final release, so a final release that follows release candidates
  lists everything they added. Such a final release also attaches the step
  from its last candidate as `run_failure_codes_diff-<tag>-from-<candidate
  tag>.json`, so the diffs chain through every release. From them a
  localizing consumer learns which codes, arguments and values to translate.
- **Generated code names its own stops.** `<pineforge/run_failure.hpp>` adds
  the helpers a strategy generated by a matching pineforge-codegen calls for
  its stops (`pine_no_data_stop`, `pine_other_symbol_stop`, `pine_array_stop`,
  `pine_collection_stop`, `pine_na_stop`, `pine_limit_stop`,
  `pine_unsupported_stop`, `pine_string_stop`, `pine_engine_invariant`), each
  with the English it prints today, and `pine_runtime_error` now throws a
  coded `std::runtime_error`. Until a codegen that calls them pairs with
  this engine, a generated array, string or request stop still reads
  `strategy_runtime_error` (or, for a C++ library refusal such as an
  out-of-range `str.substring`, the type's safety net). The runtime library's
  own refusals carry their codes already: the checks of `matrix<int>`,
  `matrix<string>` and `matrix<bool>`, maps, drawings and built-in arguments,
  so a script's `matrix.add_col` on an empty `matrix<int>` reads
  `pine_matrix_error`, not an engine fault, whatever C++ type is thrown
  (`matrix<float>` still checks no index).
- **A failed run no longer reads as a success.** A script stopped by
  `runtime.error()` with an empty message left an empty
  `strategy_get_last_error()`, and `docker/run_json.py`, which tested the text
  alone, printed a success report of the bars it had reached. The run now
  reports the code `strategy_runtime_error`, and `run_json.py` fails a run
  when the code or the text is non-empty or `strategy_last_run_status()` is 1.
  Five execution-consumer handlers that recorded a failure without any text
  now write one (`native settlement exception`, `native current execution
  exception`, `native recalculation callback exception`, `native sub-bar
  callback exception`, `native applied callback exception`) when the run
  reports no failure yet and was not aborted. A C setter that returns -1
  because it threw now leaves that exception's text and code (`unknown C++
  exception` for a non-standard one) instead of dropping its reason, unless
  the handle's run already failed, whose text and code it keeps; and a legacy
  input or override setter failure the generated strategy latched surfaces at
  the run's begin as `setting_rejected`. `scripts/run_strategy.py`,
  `scripts/run_stream_corpus.py` and the tutorial runners fail a run by the
  same rule as `run_json.py`.
- **`docker/run_json.py`'s error line carries the code.** With a library that
  exports the getters, the line is
  `{"engine":"pineforge","error":"<text>","code":"<code>","args":{...}}`;
  with an earlier library it is the line it was. Its own refusals and its
  former tracebacks carry codes of their own, and a strategy whose
  `strategy_create` returns no handle fails with `strategy_create_failed`
  before any setter runs, where the harness used to crash.
  `docker/README.md` gives the line, its caps and the failure rule.
- **`docker/run_json.py` refuses a setting the strategy cannot take.** With a
  strategy library that exports the checked settings API
  (`strategy_settings_api_version() == 1`), the harness creates and configures
  the strategy through it: an unknown input title or override key, an option
  outside its list, or a value that does not parse or is out of range fails the
  run before it starts (`setting_rejected`). Through the legacy setters,
  1.3.0 accepted some settings, ignored others and already failed some with
  text-only errors, as the executed contrasts below show. A
  library without that API keeps the legacy setters; one that exports only
  part of it, or another version, is refused
  (`strategy_library_incompatible`). A `true`, `false`, `null`, array or
  object in `--inputs` or `--overrides` is refused (`run_request_invalid`)
  where it used to reach the setter as `True` or `None`; a number is still
  passed as Python spells it.
- **Native modules record the code too.** `pineforge/native_module.hpp`'s
  `note_error` takes the code beside the text; the text-only form it had
  stays and records `engine_unclassified_error`.

#### Executed setting and self-stop contrasts

Six synthetic requests were run through the installed entrypoint on
the exact v1.3.0 pair and the pinned candidate pair, using the same 40-bar
feed. 1.4.0 refuses three requests that 1.3.0 allowed to complete:
setting a duplicated `Period` title to `"7"`, passing `"color.blue"` to
`Color`, and setting `Choice` to `"15"` outside its `[10, 20, 30]` options.
The old pair returns success reports for these requests; that wire echo
alone does not prove which native values were applied rather than ignored.

| Request | v1.3.0 result | Candidate result |
|---|---|---|
| `Period="7"` with two declarations sharing the title | Success report, exit 0 | `setting_rejected`, reason `ambiguous_key`, exit 4 |
| `Color="color.blue"` | Success report, exit 0 | `setting_rejected`, reason `expected_integer`, exit 4 |
| `Choice="15"`, options `[10, 20, 30]` | Success report, exit 0 | `setting_rejected`, reason `invalid_input_option`, exit 4 |
| `initial_capital="abc"` | Text-only error `strategy_set_override: stod`, exit 4 | `setting_rejected`, reason `expected_finite_decimal`, exit 4 |
| `initial_capital="-1"` | Text-only error `Pine adapter produced invalid native run spec field 15`, exit 4 | `setting_rejected`, reason `value_below_minimum`, exit 4 |
| `runtime.error("REL140 deliberate stop")` at `bar_index == 10` | Text-only error `REL140 deliberate stop`, exit 4 | Same text, `strategy_runtime_error`, `args: {}`, exit 4 |

These are entrypoint exits, not direct harness exits. Both invalid-capital
requests already failed in 1.3.0; the candidate reports them as coded setting
refusals before execution. The candidate's 38-code
[catalog](docker/run_failure_codes.json) classifies all five
`setting_rejected` results as **`input`**, and the deliberate script stop as
**`strategy`**. Consumers can distinguish request refusal from a script's
self-stop using the code and catalog class; exit 4 alone does not make that
distinction. These six requests illustrate the change; they are not the
complete list of refusals.

**Known diagnostic limit:** a `setting_rejected` refusal of a strategy
override carries `args.entrypoint: "strategy_set_override"` and
`args.reason`, but no override key. Its text does not name the key either:
the non-numeric capital example reads
`strategy_set_override: expected a finite decimal number`. `args.input`
names an input only when the strategy declares that title, so an unknown
input title is not named. `setting_unsupported` carries `args: {}`. The
harness stops at the first refused setting, processing inputs before
overrides. A host sending several overrides cannot identify the refused
key from that failure alone.

### Live runner: chart-timeframe input ([#353])

- **`pineforge-live` runs a Pine script on its chart clock.** `--input-tf`
  defaults to `--script-tf`, and the warmup, the confirmed-bar feed and the
  tick time boundaries are chart bars on the configured session calendar,
  each labelled at the session-aware opening of its slot. In bars mode the run
  equals the chart-timeframe batch (`run_backtest_full` with the ENDPOINTS
  magnifier distribution) on every report field and physical action; in ticks
  mode it equals the engine fed the same prints. Until now a coarser script
  was fed one-minute bars, a bracket born at a script open was held to that
  bar's close, and the runner's report differed from the batch's. A script
  and input of `1`, and a hand-written `--native-config` strategy, keep the
  handling they had. The C ABI and the report layout are unchanged.
- **Redeploy a deployment that ran a coarser script on one-minute input.** An
  explicit `--input-tf 1` with a coarser script is refused before a ledger
  exists, and a ledger an earlier runner wrote for that shape is refused on
  resume without modifying ledger database content in the read-only legacy
  identity check. This does not promise unchanged SQLite sidecar files.
  Stop the old deployment, resolve or
  redeliver its unsent actions, reconcile its open position with the receiver
  or broker (the runner never closes or migrates one), keep the old ledger for
  audit, then start a new ledger with chart-timeframe warmup and feed and no
  `--input-tf`. The runner README's *Upgrading from 1-minute input* has the
  steps.
- **Some calendars are refused until calendar-aware chart labels ship.**
  Daily, weekly and multi-day charts are refused in both modes on a calendar
  with daylight-saving transitions from warmup onward; that detection has no
  three-year bound. Standard-offset changes are checked by the tiling scan
  only within the warmup plus 1,098 days after its last bar (about three years).
  Multi-day charts are refused on a weekday-masked calendar when eligible
  opening-label gaps do not tile the chart period, as with `2D` and `3D` on
  UTC `24x7:23456`; this is not a blanket `nD` refusal (`7D` can tile). In bars mode an intraday
  period that does not tile the session's trading days is refused too: 7
  minutes on UTC 24x7; 45, 120 and 240 minutes on New York calendars (60
  works); and a split session whose reopen is off the chart grid (60 minutes
  on `0930-1130,1300-1500`; 30 works). Some split-session charts are refused
  conservatively. The tiling scan stays anchored at the original warmup end
  on restart. Startup names the refusal reason and creates no new ledger.
- **A run could exit 0 with one webhook still pending; fixed.** The delivery
  worker decided that nothing was left from a ledger scan taken before it
  read the end-of-input request, so an action committed between the two
  stayed unsent until the next start (`webhooks_pending` 1, no error). It
  reads the request first now.

### State hashes

The broker-state and source-adapter domains remain
`pineforge-broker-state/v19` and `pineforge-source-adapter/v4`; the stream
fingerprint version remains 19 and the native consumer identity remains
`native-consumer/v9`. The source adapter adds conditional folds for state
used by the exit and waypoint fixes:

- [#350] folds `void_global_issue` when set; a per-entry placement's
  `per_entry_origin` and `per_entry_units` when its origin is nonzero; and a
  nonempty per-entry exit book under `pineforge-source-per-entry-exits/v1`.
  That book includes each exit's id, cycle, side, profit/loss ticks, comment
  and children, and each child's origin, fill price, units and consumed bit.
- [#352] folds a non-NaN `forced_waypoint_print` and, during fill
  recalculation, a non-NaN `coof_fill_target_print_`, each with its own marker.
- [#349] substitutes stored feed bar/column counts for the same vector sizes,
  with the same unsigned encoding and order; no hash input is removed by
  that ownership change.

Across #350 and #352, **29 added fold lines (23 + 6)** observe state.
Adding those observations does not itself change trading behavior or
non-hash report values. The accompanying adapter corrections can change
trades, reports and the values being hashed on the affected paths.
No existing hashed field is removed or re-encoded in this range. The
unchanged enclosing epoch/domain names are not a promise of equal 1.3.0 and
1.4.0 hash values. The release harness's
SHA-256 provenance fingerprint is a separate identity, described next.

### Report keys and provenance

Successful reports keep their top-level trade, summary, diagnostics and
metrics keys, including `sharpe_tv` and `sortino_tv`. Top-level
`applied_inputs` and `applied_overrides` remain setter-wire strings.
Inside `fingerprint.provenance`, [#357] changes certified input defaults,
effective values and applied settings to their native scalar types: an
integer input value such as Length `"21"` is represented as `21`, a decimal
strategy override such as `initial_capital="12000"` as `12000.0`, a boolean
as a JSON boolean, and a string or source selector as a string. Consumers
must accept these typed values instead of assuming every applied value is a string.

A value that cannot be certified remains explicit: the input's `default`
and `value` are `null`, with a `resolution` object carrying
`status: "unresolved"`, a `reason` and `raw_default`. Its applied wire value
is retained. On the legacy-settings path, a native receipt with several
distinct `(type, default)` pairs for one title produces
`reason: "duplicate_title"` and the integer
`distinct_native_inputs` count; repeated identical pairs are not counted as
distinct inputs. Refused strategy defaults are `null` in `strategy`, with
their records under the optional `strategy_resolution` key. Unresolved
content normally remains in the fingerprint; `null` is not a certified
native value.

Only Pine transpiled during the invocation establishes producer origin.
Supplied C++ needs a supported native receipt agreeing on the value, or its
row is `foreign_unverified_source`; such a receipt is self-attested by the
supplied module. The resolver does not evaluate arbitrary C++ expressions.
The canonical encoder and feed canonicalization are unchanged, but changed
types, values, reasons/counts, generated source and build identities change
the token and digest. Existing out-of-domain refusals can still make the
whole fingerprint `null`.
The checked-settings path also makes the whole fingerprint `null` when its
receipt repeats a title; it does not emit the legacy path's per-title
duplicate record. A successful backtest can therefore have no fingerprint.
For the demonstrated repeated-title script, giving the two inputs distinct
titles is the source-derived remedy and is expected to restore the
checked-path fingerprint; the retained sample did not execute that renamed
variant. This differs from an unresolved legacy row, which can remain
inside a non-null fingerprint.

Failure objects gain string `code` and typed-object `args` beside `engine`
and `error` ([#351]); legacy libraries without the getters retain the earlier
text-only form. Empty `runtime.error` now fails, and checked-settings
refusals stop the run before execution. See the [release harness schema and
source-trust rules](docker/README.md#backtest-fingerprint) and
[run-failure vocabulary](docs/pages/run-failure-codes.md).
The [public before/after sample](docs/pages/release-1.4.0-sample.md) retains
actual 1.3.0-pair and candidate-pair observations, including the checked
path's null fingerprint and the legacy path's per-title records.

### Migration

Use engine 1.4.0 with codegen 1.4.0; earlier paired
releases remain historical examples. Regenerate and rebuild every generated
strategy and every C++ host against the new headers and archive. C loaders
can probe the two new getters before using them with older libraries.
Update JSON readers for typed/unresolved provenance and coded failures;
decode and hash the original fingerprint token bytes to verify a digest.
For inputs sent to the checked-settings API, use unique declared titles,
send colors as decimal integers for packed `0xAARRGGBB` values (opaque red
is `"4294901760"`, not a CSS/hex string or `"color.red"`), and choose values
from each input's declared `options`. A shared title is refused as
`ambiguous_key`; rename one input in the Pine source. Textual colors are
refused with `setting_rejected` and an integer-parse reason: the measured
`"color.blue"` request reports `expected_integer`; source inspection gives
`invalid_integer_or_trailing_bytes` for `"#FF0000"`, `"0xFF0000"` and `"black"`,
which were not run. The measured out-of-options `Choice` request reports
`invalid_input_option`. These are input settings in `--inputs`, separate
from `strategy()` parameters in `--overrides`. Unknown input titles or
override keys and declared numeric range violations are also refused;
see [checked settings](docs/checked-settings.md) and the
[harness setting rules](docker/README.md#the-failure-line) for the remaining
refusals and supported encodings.
For a live deployment that fed a coarser script one-minute input, reconcile
pending deliveries and positions, retain its ledger for audit, and start a
new deployment with chart-timeframe warmup/feed as described above and in
the [runner upgrade guide](runner/README.md#upgrading-from-1-minute-input).

[#346]: https://github.com/pineforge-4pass/pineforge-engine/pull/346
[#349]: https://github.com/pineforge-4pass/pineforge-engine/pull/349
[#350]: https://github.com/pineforge-4pass/pineforge-engine/pull/350
[#351]: https://github.com/pineforge-4pass/pineforge-engine/pull/351
[#352]: https://github.com/pineforge-4pass/pineforge-engine/pull/352
[#353]: https://github.com/pineforge-4pass/pineforge-engine/pull/353
[#354]: https://github.com/pineforge-4pass/pineforge-engine/pull/354
[#357]: https://github.com/pineforge-4pass/pineforge-engine/pull/357

## 1.3.0 — 2026-10-06

A minor release: `pineforge-live` admits the confirmed-bar request shapes and
the standalone close-only `varip` that a strategy generated by
pineforge-codegen 1.3.0 proves through its confirmed-bar receipt ([#342]), and
the Pine adapter follows TradingView in more exit-binding, margin-call and
fill cases ([#341], [#345], [#347]). Engine v1.3.0 pairs with
pineforge-codegen 1.3.0, the pair the release hub's image
`ghcr.io/pineforge-4pass/pineforge-release:1.3.0` carries. The GitHub release
attaches the three prebuilt tarballs, `pineforge-v1.3.0-linux-x86_64.tar.gz`,
`pineforge-v1.3.0-linux-aarch64.tar.gz` and
`pineforge-v1.3.0-macos-universal.tar.gz`, each with a `.sha256`.
`<pineforge/pineforge.h>` was v1.2.0's byte for byte, so `PF_ABI_VERSION` was still 4 <!-- verified HEAD -->
and `PF_CAPABILITIES_API_VERSION` stays 1; the two confirmed-bar calls are
per-strategy symbols the generated module defines, not runtime exports.
`native_c_api.h` and the native C++ host headers are unchanged, so no
published layout moves; the frozen historical headers and archives are
untouched. The script ABI epoch stays `engine_script_run_v19` and the state
hashes keep their domain tags; *State hashes* below lists every field 1.3.0
adds to their recipes. No report key changes (*Report keys*). The four rows of
the 1.0 C boundary that were scheduled for 1.1.0 (C-SURFACE-2: a non-mutating
execution preview, the origin and label of an applied event, a closed-trade
entry-comment accessor and a replace-options word) are not in this release
either.

- **Confirmed-bar admission in `pineforge-live` ([#342]).** A strategy
  generated by codegen 1.3.0 also defines `strategy_confirmed_bar_api_version`
  (1) and `strategy_confirmed_bar_receipt`, with the original receipt's
  signature and buffer and error protocol: canonical JSON of the lowered
  request expressions, the classified order shapes and intrabar persistence
  ([confirmed-bar extension](docs/strategy-capabilities.md#confirmed-bar-extension)).
  The runner checks that the two receipts agree. On confirmed one-minute bars
  with UTC/24x7 source settings and no external native configuration, it now
  admits one same-chart `request.security` from the proven table, each on its
  tested script clocks: `close` at `5`, `60` and `D`, `ta.sma(close, 4)` at
  `15`, `ta.ema(close, 3)` with gaps at `60`, `close[1]` at
  `timeframe.period` and Heikin-Ashi `close` at `5`; and a standalone
  close-only `varip` on script clock `1`. It still refuses by name, before
  any ledger exists, `process_orders_on_close=true` for every order shape, two
  requests, a request together with `varip`, other clocks, expressions and
  merge policies, other-symbol or unpinned feeds (symbol `""` included),
  lower-timeframe arrays and observed ticks; 1.2.0's other refusals stay. A
  library from codegen 1.2.0 has no confirmed-bar receipt and keeps 1.2.0's
  refusal of every `request.*` site and of `varip`, as does a receipt of an
  unrecognised version; a library without the capability extension runs as
  before, after the warning that its eligibility cannot be proved. The
  receipt's bytes are bound into the deployment identity. Batch backtests are
  unchanged.

- **Pine adapter: limit reach, exit binding, the carried trail and the
  margin-call schedule ([#341]).** A resting on-grid `calc_on_order_fills`
  limit that closes the position held when it was placed fills on its
  tick-built threshold, on the chart path (no magnifier intrabars), when its
  placement point does not already reach that threshold. `strategy.exit`
  binds at its call: to its entry's open lots if there are any, else to the
  entry id while that id has a working entry order, and the binding survives
  `close_all`, the close of a sibling, a flat and a reversal. That rule covers
  whole exits at absolute levels with a limit or stop parent, without
  `calc_on_order_fills`, with margins off. Under `process_orders_on_close`,
  without `calc_on_order_fills` and with margins off, a priced add of an id
  holding no lot that is still at the pyramiding cap once its bar's closes
  are done leaves the book at the next opening. A carried trail (without
  `calc_on_order_fills`, on the chart path) is reached on the tick-built print
  where that print reaches first, at its raw level, and the point order counts
  the stop and limit legs of exits that also trail. Margin calls follow
  TradingView's schedule in more cases: a short's call of `X` units is taken
  only where `X·p′·m > Q·p′·m − E` at its slipped print `p′` (`Q` the units
  held, `m` the margin requirement, `E` the equity); after a short's call the
  book is checked again lot by lot and its lagged follow-up comes at the
  bar's next path point (on a fractional lot grid, with a percent commission
  or none and one FX rate); a long's lagged follow-up also runs on whole-share
  lot grids; a `process_orders_on_close` short's call sized at the previous
  close and executed at the open is followed at that open; a deficit the
  open's check vetoed stays pending and is checked at the first path point
  whose segment touches a resting exit, before that exit; a commission-free
  long's one-unit call after a trade history uses initial capital plus the
  gains and losses sums; and a reversal or close placed at a close where a
  call is booked after it keeps the quantity the script saw. A same-side add
  at full margin is judged as the whole book at the tick-built signal close
  against the fee-charged equity there.

- **Pine adapter: margin calls at the open, the exact reversal tie and global
  exits on a held position ([#345]).** A full-margin, one-lot
  `process_orders_on_close` position (percent commission, slippage, a lot grid
  of at most 1) is called at the open after its close fill on TradingView's
  schedule: the call is sized at the source close, for longs as for shorts,
  its one-unit band and short gate are priced at the open's print, and the
  booked book is re-checked at the open's mark at that print, gated like any
  other check. Where that re-check is not short, the close-sized call's lagged
  follow-up books at the print; where it is short but books nothing (its units
  vetoed by the gate, or under one restore step), the sequence ends; and a
  short whose re-check books owes its own lagged follow-up to the bar's first
  extreme (outside the path walk's scope, to the open's print). In the
  `process_orders_on_close` path walk the lagged follow-up also runs on
  whole-share books, chains, and is dropped at a point whose own check is
  short. A leveraged book's open check runs after a market add filling there
  (slippage 0, percent commission, not `process_orders_on_close`). An
  explicit-quantity long from flat that fills at the next open is dropped
  where `sig10(sig10(E) / Q)` is below the slipped open tick (full margin,
  with slippage, not `process_orders_on_close`). A default 100 % reversal
  whose equity `E` is under its cost `sig10(Q·c′)` while `sig10(E)` reaches it
  keeps only its close leg beside resting `strategy.exit` stop and trail legs
  on a whole-unit lot grid, as it does on a clear book. A `strategy.exit` with
  no `from_entry`, called while a position is held beside an entry order of
  the other side, now binds to the held position: it took that order as its
  parent, so its exit filled bars late or only on a gapped open, a stop a tick
  late, and a relative profit or loss leg waited for a fill that never came.
  That fix applies at any margin setting.

- **Pine adapter: the position view after a close fill, a close's owed
  follow-up, open-marketable exits first and same-side global exits
  ([#347]).** Under `process_orders_on_close`, a re-issued `strategy.exit` of
  a one-lot short whose stop or limit is already through the bar's close at
  its call keeps the script's position view, as `close_all` already does for
  the size: the rest of the pass reads the pre-fill `strategy.position_size`
  and, at this exit, the pre-fill `strategy.position_avg_price`, as on
  TradingView, where it read a flat book, so an observer such as
  `strategy.position_size[1] < 0 and strategy.position_size == 0` no longer
  fires a bar early. `close_all`'s own average read is unchanged, a known
  divergence. A carried `process_orders_on_close` short's lagged follow-up
  owed to its bar's close is held through the close's own check, which still
  drops it where the close is short, and is otherwise booked after the script,
  ahead of the close's fills, at the same print; a `strategy.close(id)` of the
  whole one-lot book or a `close_all()` placed there keeps the size the script
  saw, and the excess opens as a lot of its own. An explicit stop entry placed
  at that close at pyramiding 0 is now refused as a same-side add beside that
  lot; it used to fill on the next bar. On a fractional lot grid, the
  close-sized call at the next open takes a book of several lots first in
  first out and checks its follow-up lot by lot. At a market entry that opens
  the book from flat at a bar's open (one lot, neither
  `process_orders_on_close` nor `calc_on_order_fills`), the exit legs it
  released that are already marketable at that open fill first, and the
  opening margin check runs on the book they leave. A `strategy.exit` with no
  `from_entry`, called while a position is held beside an add of the held side
  (resting at a limit or a stop, placed earlier in the same calculation, or
  queued by a fill recalculation), now binds to the held position: it took the
  pending add as its parent, so in a pyramiding script a profit or trail leg
  rested at the add's limit plus its ticks and filled at the next open, which
  could book thousands of one-bar trades, and a loss leg, or any leg beside a
  stop add, waited for the add's fill while the position ran to the end of the
  range.

- **What a script author sees ([#341], [#345], [#347]).** A script that
  reaches one of the cases above can get different fills, sizes or trade
  counts than under 1.2.0, following TradingView's trade lists in the cases
  its tapes pin. Three of the fixes: a `strategy.exit` with no `from_entry`
  binds to the held position beside an entry order of the other side
  ([#345]) and beside an add of the same side ([#347]), and a
  `process_orders_on_close` position is called at the open on TradingView's
  schedule ([#345]). Each rule is pinned by synthetic TradingView controls,
  predicted before export and committed as tests. Each has an internal switch
  that ships on; the switches are process-wide test hooks, not API, inputs or
  strategy settings. Release 1.3.0 is graded on registry baseline <!-- pf:releases[1.3.0].scoreboard.id|code -->`pineforge-parity-baseline-20261006-engine-7a1f01c0`<!-- /pf -->
  (engine <!-- pf:releases[1.3.0].scoreboard.engineCommit|short -->7a1f01c0<!-- /pf -->, the merge of [#347], which v1.3.0 equals in behaviour, and codegen <!-- pf:releases[1.3.0].scoreboard.codegenCommit|short -->3e50082f<!-- /pf -->), which
  holds <!-- pf:releases[1.3.0].scoreboard.excellent|int -->7,982<!-- /pf --> excellent / <!-- pf:releases[1.3.0].scoreboard.strong|int -->7<!-- /pf --> strong of <!-- pf:releases[1.3.0].scoreboard.graded|int -->7,989<!-- /pf --> probes,
  and <!-- pf:releases[1.3.0].scoreboard.belowStrong|int -->0<!-- /pf --> below strong. Release 1.2.0 grades <!-- pf:releases[1.2.0].scoreboard.excellent|int -->7,970<!-- /pf --> / <!-- pf:releases[1.2.0].scoreboard.strong|int -->19<!-- /pf -->.

- **Tests and documentation ([#343], [#344]).** A test pins that the
  exit-binding rule's pyramiding-cap part judges an add once, and the README's
  active scoreboard renders from the release hub's facts tokens. Neither
  changes the library.

### State hashes

The script ABI epoch (`engine_script_run_v19`), the domain tags
(`pineforge-broker-state/v19`, `pineforge-source-adapter/v4`) and the stream
fingerprint's version 19 are unchanged. Under the public contract's state-hash
rule a minor release may change a recipe only by adding a hashed field, with
the domain tags unchanged and the added field changing no trade or report, and
discloses it here; a hash only reads state, so no addition below changes a
trade or report by itself. 1.3.0 adds hashed fields in two pull requests and
removes, renames or re-encodes none. All of them are in the Pine adapter's
part of the broker-state hash, which `strategy_stream_state_hash` folds too,
and each is folded only while its new state is set, so for a run that never
reaches that state the recipe is 1.2.0's; state hashes from 1.2.0 do not
match 1.3.0's for the runs that reach it. A native C++ or C host that does not
run the Pine adapter folds none of them:

- [#341] adds, each folded only while set: a flag on a placed exit bound to
  its entry id (a whole `strategy.exit` at absolute levels, without
  `calc_on_order_fills`, called while a position is held and its entry id
  holds no lot but has a priced entry order working, with margins off); the
  exit calls kept for an entry id after a `strategy.cancel`
  withdrew the entry order they waited on (exit and entry ids, levels,
  quantity, comment and OCA name); a short's lagged margin-call follow-up owed
  at a point of a bar's path (the script bar, the point and the units); a
  margin call booked at a close after the script (the script bar, the book the
  script saw and the units called); and the carried trails re-priced for the
  bar in flight (each request and its trailing distance), which are emptied
  between bars.
- [#347] adds the opening margin checkpoint a market entry owes once the exit
  legs marketable at its open have filled (the script bar, the entry's request
  and id, and its fill), folded only while it is owed.

[#345] changes no recipe: the two adapter members it adds are transient and
never folded. The behaviour changes above also change state-hash values for
the runs they affect, with the recipe unchanged.

### Report keys

The JSON report of `docker/run_json.py`, the release image's
[report schema](docs/pages/report-schema.md), is v1.2.0's: the harness is
byte-identical, so no key is added, removed or renamed, and
`EQUITY_REPORT_KEYS` (`metrics.equity.sharpe_tv`, `sortino_tv`) stays.
`pf_report_t` and `pf_trade_t` are unchanged. Values change where the Pine
adapter changes above change trades. The runner's versioned formats
(`pineforge-native-report/v1`, `pineforge-native-report-delta/v1`,
`pineforge-live-status/v1`, `pineforge-redelivery-request/v1`) are unchanged;
the summary `pineforge-live run` prints when it stops adds a
`confirmed_bar_capabilities` member, null for a library without the receipt.

### Migration

- Regenerate strategy C++ with pineforge-codegen 1.3.0 and relink it against
  v1.3.0's headers and `libpineforge.a`. Only a regenerated module carries the
  confirmed-bar receipt. A C++ host that compiles against the Pine source
  layer rebuilds too: `PineExecutionAdapter`, `PlacementSnapshot` and
  `PineStrategyHost` under `include/pineforge/source/` gain members, so their
  layouts change inside the epoch, as the public contract allows for those
  headers. The new switch structs in `pineforge::source::detail` are test
  hooks, not API.
- A Pine script's trades can change from 1.2.0's where it reaches the adapter
  changes above, and state hashes from 1.2.0 do not match 1.3.0's for the runs
  described under *State hashes*: re-baseline stored results and hashes.
- `pineforge-live`: the ledger format is 1.2.0's, so a ledger 1.2.0 wrote
  needs no migration; a ledger written before 1.2.0 is migrated additively and
  one way, as 1.2.0 does, so back it up before upgrading from an earlier
  runner. A strategy library rebuilt against v1.3.0 is a new deployment,
  because the identity binds the library's bytes and its receipts: it starts a
  new ledger and cannot resume one an earlier build wrote. The new admission
  needs a library regenerated with codegen 1.3.0; one from codegen 1.2.0 keeps
  1.2.0's refusals.

[#341]: https://github.com/pineforge-4pass/pineforge-engine/pull/341
[#342]: https://github.com/pineforge-4pass/pineforge-engine/pull/342
[#343]: https://github.com/pineforge-4pass/pineforge-engine/pull/343
[#344]: https://github.com/pineforge-4pass/pineforge-engine/pull/344
[#345]: https://github.com/pineforge-4pass/pineforge-engine/pull/345
[#347]: https://github.com/pineforge-4pass/pineforge-engine/pull/347


## 1.2.0 — 2026-10-05

A minor release: it adds to the C ABI. `<pineforge/pineforge.h>` declares the
compiled execution-capabilities extension, the define
`PF_CAPABILITIES_API_VERSION` (1) and the calls
`strategy_capabilities_api_version` and `strategy_capabilities_receipt`, which
a strategy generated by pineforge-codegen 1.2.0 defines ([#332]). Engine v1.2.0
pairs with pineforge-codegen 1.2.0, the pair the release hub's image
`ghcr.io/pineforge-4pass/pineforge-release:1.2.0` carries. The GitHub release
attaches the three prebuilt tarballs, `pineforge-v1.2.0-linux-x86_64.tar.gz`,
`pineforge-v1.2.0-linux-aarch64.tar.gz` and
`pineforge-v1.2.0-macos-universal.tar.gz`, each with a `.sha256`.
`PF_ABI_VERSION` was still 4: `pineforge.h` only gains declarations and one <!-- verified HEAD -->
updated comment, and `native_c_api.h` and the native C++ host headers are
unchanged, so no published layout moves; the frozen historical headers and
archives are untouched. The script ABI epoch stays `engine_script_run_v19` and
the state hashes keep their domain tags; *State hashes* below lists every
field 1.2.0 adds to their recipes. No report key changes (*Report keys*). The
four rows of the 1.0 C boundary that were scheduled for 1.1.0 (C-SURFACE-2: a
non-mutating execution preview, the origin and label of an applied event, a
closed-trade entry-comment accessor and a replace-options word) are not in this
release either.

- **Compiled execution capabilities ([#332]).** The extension is
  `PF_CAPABILITIES_API_VERSION` 1, `strategy_capabilities_api_version()` and
  `strategy_capabilities_receipt()`. A strategy generated by codegen 1.2.0
  defines both calls and the runtime library does not, so a host looks them up
  with `dlsym`; a module from an earlier codegen lacks them. The receipt is
  immutable canonical JSON of the strategy's compiled execution declarations
  and its analyzed request and feed requirements, read through the checked
  settings caller-buffer protocol. It proves declarations, not that a stream
  reproduces the batch. [docs/strategy-capabilities.md](docs/strategy-capabilities.md)
  gives the version 1 schema.

- **Close-only admission in `pineforge-live` ([#332]).** Before it opens the
  ledger, the runner reads a library's receipt and refuses, by name, what its
  close-only stream cannot honour: intrabar calculation (`calc_on_every_tick`,
  `calc_on_order_fills`, `calc_on_every_history_tick`),
  `process_orders_on_close`, the bar magnifier, standard-OHLC fills, a nonzero
  `backtest_fill_limits_assumption`, a declaration-owned timeframe,
  account-currency conversion, auxiliary, native and recorded request feeds,
  historical probe overrides, `varip`, unresolved declarations, and every
  `request.*` site whatever its timeframe. Uses of `barstate.islast`,
  `barstate.islastconfirmedhistory`, `last_bar_index`, `last_bar_time`,
  `barstate.isrealtime` and `timenow` are refused too, display-only uses
  included. Accepted receipt bytes are bound into the deployment identity. A
  library without the extension runs as before, its requests included, after a
  warning that its eligibility cannot be proved; the warning is no proof.
  Capability checks do not change default batch computation, matching or
  margin.

- **Native runner service operation ([#331]).** `run --status-file PATH`
  publishes health, readiness and metrics (`pineforge-live-status/v1`)
  atomically, at most every `--status-interval S` seconds (default 1, 1..300)
  and at once on a lifecycle or readiness change and at exit; a publication I/O
  failure exits 1 after the committed input is kept. `probe --status-file PATH
  --max-age S [--ready]` (S 1..86400) gives a container probe exit 0 or 1.
  `--feed-idle-timeout S` and `--feed-message-timeout S` (default 15 each,
  1..300) bound intake separately; a WebSocket PONG cannot extend a message's
  assembly. With `run --control-dir PATH`, `redeliver --ledger L --deployment
  D --target T [--from N] [--failed-only] --control-dir PATH` submits a live
  redelivery to the running owner, with unchanged delivery IDs, durable
  deduplication and an append-only attempt audit; a bad control entry is kept,
  counted as `control_errors` and logged once, never fatal, and at most 256
  acknowledgements, each with a sanitized reason, are kept. Offline redelivery
  still refuses a running ledger. `--max-ledger-bytes N` (default 0,
  unlimited) stops after a whole message, with its input, actions and reports
  intact, and exits 3. SIGINT and SIGTERM finish or roll back the current
  message and cancel delivery promptly; a graceful signal stop of `run` or of
  offline `redeliver` now exits 0, not 130 (`actions --follow` keeps 130).
  Fatal errors exit 1 and an offline redelivery that leaves selected actions
  failed or pending exits 2. [Service operation](runner/README.md#service-operation)
  gives the schemas, bounds, restart semantics and supervisor grace periods.
  The runner still opens no inbound listener and ingests no venue fills.

- **Native cumulative reports ([#331]).** `pineforge-live report --ledger L
  [--deployment D] [--at-input N]` exports the cumulative engine report
  (`pineforge-native-report/v1` JSON) at any committed input cursor: every
  `pf_report_t` field, equity, open profit and the closed trades. The ledger
  stores reports as append-only `pineforge-native-report-delta/v1` rows
  instead of a full copy per input, and export rebuilds the byte-identical
  report. Each export re-verifies an append-only SHA-256 integrity chain over
  the committed inputs, stored state hashes, actions and report rows, so a
  ledger written before 1.2.0 needs one verified `run` replay to fill in its
  reports and digests before it exports. `run --report-jsonl` mirrors each new
  cumulative report to stdout as before; `run --report-jsonl=full` is an
  explicit alias, and `run --report-jsonl=delta` opts into delta output.
  A closed pipe exits 1, not SIGPIPE, and loses no input.
  The runner keeps tracing off and refuses to export a nonempty trace. A
  confirmed-bar run's report is checked field by field against a batch
  backtest of the same bars; the one tested difference is that a batch seals a
  trailing partial script bucket the live run keeps provisional ([cumulative
  reports](runner/README.md#cumulative-reports)). This runner change leaves the
  engine library and batch behaviour as they were.

- **Delivery wording ([#333]).** The runner guide states that a receiver can
  get the same request more than once, from a transport retry or
  libcurl replaying a POST on a reused connection, and must deduplicate on the
  stable `Idempotency-Key`: the runner retries a failed delivery at most twice
  and then does not re-send it by itself. The routing end-to-end test no longer
  races on wall-clock timing.

- **Pine adapter: exit children at one point and the callback lifecycle
  ([#328]).** When one point of a bar's path triggers the children of a
  `strategy.exit` that names no entry, the adapter fills them one at a time in
  TradingView's entry-id order, one closed row per settled slice with its
  share of the fees, where it booked one fill for the whole position; the
  shapes TradingView's tapes do not reach keep the one fill, and so does every
  run under `calc_on_order_fills`, `process_orders_on_close` or an intrabar
  feed.
  `strategy.wintrades`, `losstrades`, `eventrades` and the gross sums count the
  added rows. A named stop whose limit entry fills at a point the stop is
  already through fills at once, at the entry's fill with the stop's slippage
  (without `calc_on_order_fills` or an intrabar feed).
  `trail_points` convert to `ceil(trail_points - 8e-3 * mintick)` ticks, a
  tolerance that scales with the tick, instead of `ceil(trail_points - 5e-5)`,
  which stays the rule without a usable mintick; the comment of
  `strategy_pending_order_effective_levels` in `<pineforge/pineforge.h>` states
  the new rounding. After a declined reversal kills the held position's stop
  and limit exits, a later re-issue, changed or not, is a new live order; an
  unchanged re-issue used to keep the killed row. Under
  `calc_on_order_fills`, a limit exit born in a recalculation inside a leg
  reaches the leg's end only on that waypoint's tick-built print.

- **Pine adapter: margin, sizing and admission for one-position books
  ([#330]).** With no commission reserved out of the sizing money, point
  value 1, no FX series and a power-of-ten lot step, a default
  percent-of-equity quantity is the floor of the shortest decimal of
  TradingView's ten-significant-digit equity over the price (6.279, not
  6.2789); elsewhere the earlier floor stands. Under `process_orders_on_close`
  a default percent market order with a percentage commission is sized on its
  slipped price, grossed up by that commission. An explicit quantity opening
  from flat at full margin is judged at its signal close. Inside the regime
  TradingView's tapes pin (no fee, point value 1, no FX series, a power-of-ten
  lot step, at most one open lot), realized money is TradingView's two sums,
  gains and losses, rather than the engine's equity. Margin calls follow
  TradingView in more cases: a dust restore calls one unit; a single long
  lot's one-unit residual call is checked at the open, the low and the close
  without slippage, and at each bar's open with slippage, where negative free
  cash also calls the unit; a close placed after a call under
  `calc_on_order_fills` fills at the bar's next point; and a `close_all` is
  sized before the close point's call.

- **Pine adapter: explicit quantities, the script's equity mark, bar fills
  under `process_orders_on_close` and the session clock ([#334]).** On a
  power-of-ten lot grid, an explicit `strategy.entry` quantity that the grid's
  1e-6 tolerance snapped up to a grid point now floors to its shortest decimal
  (3124.9999999999973 trades 3124); it used to stay off the grid and never
  fill. Script-visible `strategy.equity` and `strategy.openprofit` mark an open
  position at the close rounded to the tick when the close lies off the tick
  grid (half-cent closes); the report and the kernel's own marks are
  unchanged. Under `process_orders_on_close`, a stop entry and its bracket that
  both fill inside one bar settle before the close-time script. `time()` and
  `time_close()` with an intraday timeframe and the script's own session
  argument read TradingView's session clock across a daylight-saving switch;
  the tapes cover New York and London only, and other zones follow the same
  form untaped.

- **Pine adapter: admission at the fill, close-first entries, the opening's
  order, exit tombstones and pyramiding records ([#335]).** TradingView admits
  an order in two halves, at the signal close and at the fill, and the adapter
  now applies the fill half: an order drops whole when the price its
  signal-close equity affords, on TradingView's ten significant digits, is
  under the slipped tick-built fill quote, and a reversal refused at its
  signal stays placed and drops at its fill. An entry the script places on
  the same bar behind its own `strategy.close(<held id>)` or
  `strategy.close_all()` of the opposite position is admitted by the money
  check alone and fills from flat with its frozen quantity. At the open,
  queued orders fill first, then the exits the opening print reaches, then the
  margin check on what is left; two shapes keep the earlier order, which
  [docs/pine-adapter-kernel-notes.md](docs/pine-adapter-kernel-notes.md)
  lists. A partial exit child that filled is not
  revived for the entry fill it filled under. Under pyramiding above one, the
  cap counts one record per entry fill not yet booked instead of the physical
  lots. These rules apply only on a power-of-ten lot grid, and some shapes
  keep the earlier rules.

- **What a script author sees ([#328], [#330], [#334], [#335]).** A script
  that reaches one of the cases above can get different fills, sizes or trade
  counts than under 1.1.0, following TradingView's trade lists in the cases
  its tapes pin. Where a rule has an internal switch it ships on; the switches
  are process-wide test hooks, not API, inputs or strategy settings. Release
  1.2.0 is graded on registry baseline
  `pineforge-parity-baseline-20261005-engine-52292db9` (engine 52292db9, the
  merge of [#339], which v1.2.0 equals in behaviour, with codegen 48e7a13b):
  7,970 excellent / 19 strong of 7,989 probes, none below strong. Release
  1.1.0 grades 7,951 / 38.

- **Per-bar cost ([#336], [#338], [#339]).** #336 removes per-bar work that
  the margin, sizing and admission rules above added. #338 removes temporary
  strings and repeated lookups on the native stream's confirmed-bar path.
  #339 reads each day's session occurrences once per call of the session
  clock behind `time()` and `time_close()` and stops copying their string
  arguments. None of them changes a trade, a report or a state-hash value.

- **Documentation ([#337]).** The README's main scoreboard renders from the
  release hub's facts tokens at engine 6b77f061 and codegen 285ac035; release
  scoreboards keep their own numbers.

### State hashes

The script ABI epoch (`engine_script_run_v19`), the domain tags
(`pineforge-broker-state/v19`, `pineforge-source-adapter/v4`) and the stream
fingerprint's version 19 are unchanged. Under the public contract's state-hash
rule a minor release may change a recipe only by adding a hashed field, with
the domain tags unchanged and the added field changing no trade or report, and
discloses it here; a hash only reads state, so no addition below changes a
trade or report by itself. 1.2.0 adds hashed fields in three places and
removes, renames or re-encodes none. All three are in the Pine adapter's part
of the broker-state hash, which `strategy_stream_state_hash` folds too, so
state hashes from 1.0.0, 1.0.1 and 1.1.0 do not match 1.2.0's for the runs
that reach them; a native C++ or C host that does not run the Pine adapter
folds none of them:

- [#328] adds the key count of TradingView's entry-id table, a running digest
  of its ids and its two peak sizes, folded once the table holds two ids or a
  peak passed 13 keys. The table takes each `strategy.entry` or
  `strategy.order` id at its first opening fill, so a script that opens
  positions under two or more ids folds it from the second id's first fill on.
- [#330] adds TradingView's realized money as two sums, gains and losses, with
  the closed-trade count, folded only when their sum differs in any bit from
  the engine's net profit.
- [#335] adds, each folded only while set: two flags on a placed order (a
  close-first entry, a reversal refused at its signal), the pyramiding records
  under pyramiding above one, the tombstones of partial exit children that
  filled, and the close-first fact of the current script calculation.

[#338] hands three string literals to the native continuation hash without a
temporary `std::string`; the words it folds are the same. The behaviour
changes above also change state-hash values for the runs they affect, with the
recipe unchanged.

### Report keys

The JSON report of `docker/run_json.py`, the release image's
[report schema](docs/pages/report-schema.md), is v1.1.0's: the harness is
byte-identical, so no key is added, removed or renamed, and
`EQUITY_REPORT_KEYS` (`metrics.equity.sharpe_tv`, `sortino_tv`) stays.
`pf_report_t` and `pf_trade_t` are unchanged. Values change where the Pine
adapter changes above change trades. The runner's new outputs are versioned
runner formats, not report keys: the `pineforge-live report` document
(`pineforge-native-report/v1`), the ledger's `pineforge-native-report-delta/v1`
rows, the status file (`pineforge-live-status/v1`) and the redelivery request
(`pineforge-redelivery-request/v1`).

### Migration

- Regenerate strategy C++ with pineforge-codegen 1.2.0 and relink it against
  v1.2.0's headers and `libpineforge.a`. Only a regenerated module carries the
  capability receipt.
- A Pine script's trades can change from 1.1.0's where it reaches the adapter
  changes above, and state hashes from 1.1.0 do not match 1.2.0's for the runs
  described under *State hashes*: re-baseline stored results and hashes.
- `pineforge-live`: back up a ledger before upgrading; 1.2.0 migrates it
  additively and one way, and earlier runners cannot open the migrated ledger.
  A ledger written before 1.2.0 needs one verified `run` replay before
  `report` exports it. A strategy library rebuilt against v1.2.0 is a new
  deployment, because the identity binds the library's bytes (and a
  regenerated library's capability receipt): it starts a new ledger and
  cannot resume one an earlier build wrote. A graceful signal stop of `run` or
  of offline `redeliver` exits 0 instead of 130, so a supervisor that read 130
  as a clean stop now reads 0. A regenerated library whose receipt names a
  requirement the close-only stream cannot honour is refused before the
  ledger opens.

[#328]: https://github.com/pineforge-4pass/pineforge-engine/pull/328
[#330]: https://github.com/pineforge-4pass/pineforge-engine/pull/330
[#331]: https://github.com/pineforge-4pass/pineforge-engine/pull/331
[#332]: https://github.com/pineforge-4pass/pineforge-engine/pull/332
[#333]: https://github.com/pineforge-4pass/pineforge-engine/pull/333
[#334]: https://github.com/pineforge-4pass/pineforge-engine/pull/334
[#335]: https://github.com/pineforge-4pass/pineforge-engine/pull/335
[#336]: https://github.com/pineforge-4pass/pineforge-engine/pull/336
[#337]: https://github.com/pineforge-4pass/pineforge-engine/pull/337
[#338]: https://github.com/pineforge-4pass/pineforge-engine/pull/338
[#339]: https://github.com/pineforge-4pass/pineforge-engine/pull/339

## 1.1.0 — 2026-10-04

A minor release: it adds to the C ABI. `<pineforge/pineforge.h>` declares six
more functions, the checked settings calls that a strategy generated by
pineforge-codegen 1.1.0 exports ([#317]). It also fixes the v1.0.0 and v1.0.1
known issue of stale `request.security` values in live streams ([#325]). Engine
v1.1.0 pairs with pineforge-codegen 1.1.0, the pair the release hub's image
`ghcr.io/pineforge-4pass/pineforge-release:1.1.0` carries; codegen 1.1.0 also
lists the other symbols' feeds a script requests
(`transpile_full()["requests"]`), the feeds the harness's `--symbol-feeds`
installs ([#327]). The GitHub release attaches the three prebuilt tarballs,
`pineforge-v1.1.0-linux-x86_64.tar.gz`, `pineforge-v1.1.0-linux-aarch64.tar.gz`
and `pineforge-v1.1.0-macos-universal.tar.gz`, each with a `.sha256`.
`PF_ABI_VERSION` was still 4: `pineforge.h` only gains declarations, and <!-- verified HEAD -->
`native_c_api.h` and the native C++ host headers are unchanged, so no published
layout moves; the frozen historical headers and archives are untouched. The
script ABI epoch stays `engine_script_run_v19` and the state hashes keep their
domain tags; *State hashes* below lists every change to their values. The
installed header `pineforge/live_parser.h` is removed with the runner's parser
plugins ([#320]); no surface of the [public
contract](docs/pages/public-contract.md) covers it. The four rows of the 1.0 C
boundary that were scheduled for 1.1.0 (C-SURFACE-2: a non-mutating execution
preview, the origin and label of an applied event, a closed-trade entry-comment
accessor and a replace-options word) are not in this release.

- **Per-bar performance.** Per-bar cost restored on the batch and stream paths
  (no behaviour change).

- **Checked strategy settings ([#317]).** The six functions are
  `strategy_settings_api_version`, `strategy_create_checked`,
  `strategy_set_input_checked`, `strategy_set_override_checked`,
  `strategy_get_effective_settings` and `run_backtest_full_checked`, with the
  status codes `pf_settings_status_t` and `PF_SETTINGS_API_VERSION` 1. With them
  a C host refuses a bad input or override before a run (an unknown or ambiguous
  key, an invalid enum, boolean or number, a declared range violation) with a
  status code and a message, keeping the previous value; reads a JSON receipt of
  every declared input and supported override with its default and effective
  value; and runs a batch backtest that returns a status instead of letting a
  C++ exception out. Look up `strategy_settings_api_version` with `dlsym`: a
  module generated by an earlier codegen lacks all six and keeps the legacy
  calls. The generated code uses `include/pineforge/checked_settings.hpp`;
  [docs/checked-settings.md](docs/checked-settings.md) is the guide.

- **C++ exceptions stop at the C ABI ([#317]).** A module generated by codegen
  1.1.0 catches them at every C entry point, the legacy ones included: a legacy
  run or setter that throws leaves the entry point and the message in
  `strategy_get_last_error`, and a batch call returns the existing empty-report
  failure. Two behaviours change. A legacy setter that throws refuses every
  later batch run and stream begin on that handle; recreate the handle. A
  stream begin whose script preparation throws fails, with NOT_COMPLETED from
  `strategy_last_run_status`, instead of starting; batch keeps its behaviour
  for those exceptions. `pineforge-live` uses the checked calls when the
  strategy has them: it refuses bad settings before it opens the ledger, and it
  adds the effective-settings receipt to the deployment identity and to the run
  summary (`effective_settings`). A strategy regenerated with codegen 1.1.0
  therefore cannot resume a ledger its earlier build wrote. With a strategy
  from an earlier codegen the runner warns and keeps the legacy behaviour.

- **Confirmed-bar streams compute what the batch computes ([#325]).** A native
  stream fed confirmed bars now applies the same TradingView-parity rules as a
  batch backtest over the same bars, so its trades can differ from 1.0.1's and
  now follow the batch backtest's, apart from the look-ahead and
  calendar-boundary limits the streaming guide's new *Backtest vs live* section
  lists. Rules that streams had switched off are now chosen by the input:
  historical semantics for batch and confirmed-bar input, observed-print
  semantics only for genuine tick input. This fixes the v1.0.0 and v1.0.1 known
  issue ([#323]): in a stream whose input and script timeframes are equal,
  same-chart `request.security` values, Heikin-Ashi requests included, no
  longer stop updating after the first realtime bar, because each newly
  observed confirmed bar now reaches the requested-series evaluator. Two
  stream-only fill differences also go: both-sided stop entries with default
  sizing, and `process_orders_on_close` attribution. Batch results are
  unchanged. A stream still refuses a missing confirmed bar and
  `calc_on_order_fills`.

- **Pine adapter parity ([#315], [#316]).** The adapter follows TradingView's
  trade lists in more cases: same-bar entries under pyramiding; opening margin
  checks on TradingView's opening schedule, gap-open checks kept; stop
  reversals sized from their placed units; FIFO closes that split a lot, which
  no longer leave a zero-quantity remainder; the trail extreme and the closing
  stop carried through an opening fill's callback; all-in entries admitted
  against the buying power at the order's source time; named percentage exit
  targets sized from the live entry's ancestry; `request.security` calendar
  history that no longer depends on auxiliary feeds, with full-day minute
  requests published at the session close, early closes included; a stream
  report's cumulative mark kept at a range end; a repeated short margin check
  that reuses a resolved margin-call fill instead of applying slippage twice;
  and exact fractional reversals under default and one-pyramid sizing, with a
  short opening stop on a bar that opens at its high booked the way
  TradingView's callbacks book it. The range-end change moves no fill: a
  realtime stream that reaches its range end no longer re-marks its stored
  terminal equity point or re-folds its equity extremes, and the report shows
  the re-marked last point through a presentation hook instead, so that
  stream's equity extremes and per-bar state hashes change while its trades
  stay the same. A script that reaches one of these cases can get different
  fills, sizes or trade counts than under 1.0.1. #315 moves 35 probes from
  strong to excellent and #316 three more.

- **Tick-built bar volume ([#319]).** In a stream fed with ticks, the forming
  bar sums its prints' quantities exactly when the run's quantity grid is a
  decimal step (1, 0.1, 0.01, …) and with compensated summation otherwise, so
  it carries the volume that the same bar built offline from the same prints
  has. Confirmed-bar input and batch runs are unchanged. Its hash change is
  listed under *State hashes*.

- **Report-only terminal quote ([#321]).** A magnified intraday batch run can be
  given the chart's terminal quote: `scripts/run_strategy.py` takes the terminal
  bar's time and close from the chart feed that
  `PINEFORGE_RUN_REPORT_CHART_QUOTE` names (pinned by
  `PINEFORGE_RUN_REPORT_CHART_QUOTE_SHA256`), a C host sets the
  metadata keys `report_terminal_quote_time_ms` and
  `report_terminal_quote_close` with `strategy_set_syminfo_metadata`, and a C++
  host calls `PineStrategyHost::set_report_terminal_quote`. The report then
  prices a position still open at the range end, the synthetic `open_at_end`
  row, at that quote: the row's exit fields, P&L and commission, the net
  profit, the last equity point and the metrics derived from them change;
  fills, the book, the hashes and the trace do not. Without the input nothing
  changes, and `docker/run_json.py` does not read it.
  [docs/report-terminal-quote.md](docs/report-terminal-quote.md) lists the
  fields and the limits.

- **Grader distinct-entry identity ([#313]).** `scripts/verify_corpus.py`
  checks an engine entry against every TradingView entry key with the same time
  and direction, not only the keys with several Signals: a price equal to one
  key counts only there, and a price within tolerance of a multi-Signal key and
  of another key refuses *excellent*. Trade matching and the thresholds are
  unchanged; the README's *Distinct-entry identity* section states the rule.

- **Harness symbol feeds ([#327]).** `docker/run_json.py --symbol-feeds`
  (`PINEFORGE_SYMBOL_FEEDS` in the image entrypoint) installs other symbols'
  bars for `request.security` on another symbol, which the harness did not do
  before: a JSON index keyed by the exact symbol string the script passes and
  by timeframe, each symbol with its catalog `syminfo` and one OHLCV CSV per
  timeframe, installed through `strategy_set_symbol_facts` and
  `strategy_set_symbol_feed` (C ABI calls since 1.0.0). Nothing aggregates
  another symbol's bars, so a `1` feed serves neither a `240` nor a `D`
  request; the run is historical only, with at most 256 symbols and 256 feeds
  in one index. Unset, nothing changes. An index or feed the harness cannot
  install fails the run (one `{"engine":"pineforge","error":...}` line whose
  error begins `--symbol-feeds:`, harness exit 1, entrypoint exit 4), and what
  it installed is recorded as `applied_runtime.symbol_feeds`, so such a run has
  its own fingerprint digest. The change is in the harness alone; the release
  hub's image passes `PINEFORGE_SYMBOL_FEEDS` to it as `--symbol-feeds`
  (pineforge-release#23). [docker/README.md](docker/README.md) gives the index
  format and the limits.

- **Harness lot grid ([#322]).** `docker/run_json.py` applies `mincontract`
  from the `--syminfo` (`PINEFORGE_SYMINFO`) file as the engine's lot grid, the
  metadata key `qty_step` plus the `mincontract` key a script's
  `syminfo.mincontract` reads, so order quantities are floored to the lot and a
  percent-of-equity strategy no longer trades sub-lot quantities; v1.0.1's
  harness ignored `mincontract`. Absent or `null` changes nothing: for the same
  strategy library the report and its fingerprint are as before, apart from
  `elapsed_seconds`. Instead of running without the grid, the run fails (one
  `{"engine":"pineforge","error":...}` line, harness exit 1, entrypoint exit 4)
  when `mincontract` is not a positive finite number, with the message
  `syminfo.mincontract must be a positive finite number, got <the value as
  JSON>`, or when `mincontract` is set and the strategy library has no
  `strategy_set_syminfo_metadata`, with the message `the strategy library has
  no strategy_set_syminfo_metadata, so syminfo.mincontract cannot be applied`.
  An applied grid is recorded as `applied_runtime.syminfo`, so a gridded run has
  its own fingerprint digest. The change is in the harness alone; the release
  hub copies `docker/run_json.py` from the engine tag, so `pineforge-release`
  1.1.0 carries it.

- **Native runner routing and delivery ([#320]).** Webhooks are optional;
  `--webhook-routes` adds first-match per-action targets and payload
  `pineforge-native-order-action/v2`.
  New `actions`, `status` and offline `redeliver` commands expose the journal and
  delivery audit. `redeliver` requires the ledger's `--deployment` identity.
  Existing `--webhook-url` deployments keep one default target, exact v1 payload
  bytes and event-id idempotency keys, but delivery behavior changes: HTTP errors
  are final, normal runs exit 0 even with failed deliveries, and `--max-attempts N`
  caps transport retries at `min(2, N-1)` rather than stopping computation.
  Default delivery timeouts are now 2 s connect / 5 s total (formerly 5 s / 15 s).
  Fatal exits drain for at most one total timeout and report unsent actions;
  SIGINT/SIGTERM exit 130. Redelivery exits 2 for failed or pending selections.
  Schema-1 native ledgers migrate additively to an append-only delivery log without
  rewriting actions. This migration is one-way: older runner binaries cannot open
  the migrated ledger. Back up the ledger before upgrading. This runner change
  leaves the engine library as it was.

- **Runner tooling removal ([#320]).** The native live runner accepts only
  normalized PineForge feed events from stdin, files, or a user's own
  HTTP/WebSocket feed service. The installed `pineforge/live_parser.h` header, its
  `PF_LIVE_PARSER_*` types/constants and `pf_live_parser_abi_version` /
  `pf_live_parse_message` plugin exports, the `--parser` / `--parser-config`
  flags, and the example plugin are removed. This breaks callers that included
  that header, authored native parser plugins, or passed raw provider messages
  through the runner. Migrate translation to an **external feed adapter** that
  emits [PineForge feed events](runner/README.md#feed-format); feed URLs address
  that adapter, not an exchange. The outbound order-action webhook remains.
  Strict native runner configurations now also require 1m input; higher script
  timeframes still aggregate those minutes.
  This change itself alters no versioned engine `PF_API` export, native C++
  surface, script ABI epoch or engine behavior. Frozen historical ABI header
  manifests and archives remain intact. For a strategy without the checked
  settings calls, plugin-free ledger identity bytes remain unchanged; ledgers
  bound to removed plugins cannot be resumed by this runner and must not be
  silently rewritten.

- **Documentation ([#312], [#318], [#323], [#324]).** The README's new *How a
  change is judged* section states the merge rule's zero-score outcome as it is
  now: a score of exactly 0 passes only when nothing got worse (#312). The
  parity figures of the README and the docs pages render from the release hub's
  public facts tokens, kept in step by `lab facts render` and `lab facts check`,
  and the README keeps a release's grades apart from main's scoreboard (#318);
  the README's Parity and Trades badges render as images again (#324). The
  streaming page gains a *Known issues* section (#323).

- **Known issue fixed ([#323], [#325]).** The stream `request.security` known
  issue that #323 documented for v1.0.0 and v1.0.1 is fixed in 1.1.0 by #325
  (above); the README keeps the note and links to the streaming page, which
  keeps the workaround for those versions.

### State hashes

The script ABI epoch (`engine_script_run_v19`) and the domain tags
(`pineforge-broker-state/v19`, `pineforge-source-adapter/v4`) are unchanged. A
behaviour change above changes state-hash values for the runs it affects while
the recipe (which fields are hashed and how they are encoded) stays the same;
#315's range-end change, for example, changes a realtime stream's per-bar
hashes and leaves its trades as they were. Under the public contract's
state-hash rule, amended in this release, a minor release may also change a
recipe by adding a hashed field, with the domain tags unchanged, when the added
field changes no trade or report, and discloses it here. 1.1.0 adds hashed
fields in four places and removes, renames or re-encodes none, so state hashes
from 1.0.0 and 1.0.1 do not match 1.1.0's for the runs that reach them:

- [#315] adds a record to the Pine adapter's part of the broker-state hash: the
  original request, placement and submission context of a same-bar market entry
  that joins a fixed market batch, folded only while such an entry is pending,
  a state #315 introduces.
- [#316] adds an opening stop's next-waypoint flag
  (`coof_open_stop_next_waypoint`) to the same adapter state, on each hashed
  placement and on the adapter, each folded only when set; the witness rows
  `Random44/0/0` and `Random44/0/1` were re-pinned with their trades hash
  unchanged (13 trades each).
- [#319] adds to the native continuation hash, which the broker-state hash
  folds, both tick-volume accumulators together with the partial bar and its
  script-bar open, in an observed-tick stream and only where an accumulator is
  not at its default or redundant with the bar's published volume; every
  existing tick, bar and batch pin holds.
- [#325] adds stream-only state to the Pine scheduler's part of the
  broker-state hash: whether the input is observed ticks, the confirmed-input
  counters and the retained confirmed input bars. A batch run folds none of it.
  The witness rows `Stream/0/0` and `Stream/0/1` were re-pinned with their
  trades hash too (the trade count stays 5), because the same change makes the
  stream compute what the batch computes.

### Report keys

The JSON report of `docker/run_json.py`, the release image's
[report schema](docs/pages/report-schema.md), from v1.0.1 to v1.1.0:

- No key is removed or renamed. `EQUITY_REPORT_KEYS` is unchanged:
  `metrics.equity.sharpe_tv` and `sortino_tv` stay.
- Added: `applied_runtime.syminfo`, `{"qty_step": <float>, "mincontract":
  <float>}`, present only when the `--syminfo` (`PINEFORGE_SYMINFO`) file
  carries a valid `mincontract` and absent otherwise.
  `fingerprint.provenance.runtime` holds the same fields as `applied_runtime`,
  so a gridded run's fingerprint differs from the gridless run's, and a gridless
  report is the one v1.0.1's harness writes for the same strategy library,
  apart from `elapsed_seconds`.
- Added: `applied_runtime.symbol_feeds`, `{"canonicalization":
  "pf-symbol-feed-barc-close-le-v1", "symbols": {"<symbol string>": {"facts":
  {...}, "feeds": {"<timeframe>": {"bars": <int>, "first_ts": <int>, "last_ts":
  <int>, "source_values_sha256": "<hex>"}}}}}`, present only when
  `--symbol-feeds` (`PINEFORGE_SYMBOL_FEEDS`) installed at least one symbol and
  absent otherwise; `first_ts` and `last_ts` appear only for a feed with bars.
  `facts` holds the catalog facts that were set, `canonical`, `type`,
  `timezone`, `session` and `currency` as strings and `mintick` as a number,
  each only when the index gives it. `fingerprint.provenance.runtime` holds the
  same fields, so a run with symbol feeds has its own fingerprint.
- Failure output: the existing one-line `{"engine":"pineforge","error":...}` on
  stdout, harness exit 1 and image entrypoint exit 4 (the existing
  backtest-failure code), with new messages: the lot grid's
  `syminfo.mincontract must be a positive finite number, got <the value as
  JSON, cut at 80 characters>` and `the strategy library has no
  strategy_set_syminfo_metadata, so syminfo.mincontract cannot be applied`, and
  the symbol feeds' messages, each beginning `--symbol-feeds:` (an index or
  feed it cannot read or refuses, a library without `strategy_set_symbol_facts`
  / `strategy_set_symbol_feed`, or a fact or feed the engine refuses).

### Migration

- Regenerate strategy C++ with pineforge-codegen 1.1.0 and relink it against
  v1.1.0's headers and `libpineforge.a`. Only a regenerated module has the
  checked settings calls and stops C++ exceptions at its C entry points.
- Back up a native runner ledger before upgrading: its migration to the
  delivery log is one-way, and older runner binaries cannot open the migrated
  ledger. A ledger bound to a removed parser plugin cannot be resumed, and a
  strategy regenerated with codegen 1.1.0 needs a new deployment.
- A confirmed-bar stream's trades can change from 1.0.1's ([#325]), and state
  hashes from 1.0.0 and 1.0.1 do not match 1.1.0's for the runs *State hashes*
  lists: re-baseline stored stream results and hashes.
- Code that included `pineforge/live_parser.h` or wrote a parser plugin moves
  that translation into an external feed adapter that emits
  [PineForge feed events](runner/README.md#feed-format).

[#312]: https://github.com/pineforge-4pass/pineforge-engine/pull/312
[#313]: https://github.com/pineforge-4pass/pineforge-engine/pull/313
[#315]: https://github.com/pineforge-4pass/pineforge-engine/pull/315
[#316]: https://github.com/pineforge-4pass/pineforge-engine/pull/316
[#317]: https://github.com/pineforge-4pass/pineforge-engine/pull/317
[#318]: https://github.com/pineforge-4pass/pineforge-engine/pull/318
[#319]: https://github.com/pineforge-4pass/pineforge-engine/pull/319
[#320]: https://github.com/pineforge-4pass/pineforge-engine/pull/320
[#321]: https://github.com/pineforge-4pass/pineforge-engine/pull/321
[#322]: https://github.com/pineforge-4pass/pineforge-engine/pull/322
[#323]: https://github.com/pineforge-4pass/pineforge-engine/pull/323
[#324]: https://github.com/pineforge-4pass/pineforge-engine/pull/324
[#325]: https://github.com/pineforge-4pass/pineforge-engine/pull/325
[#327]: https://github.com/pineforge-4pass/pineforge-engine/pull/327
[#664]: https://github.com/pineforge-4pass/pineforge-engine/issues/664

## 1.0.1 — 2026-10-02

A documentation-only release that pairs with pineforge-codegen 1.0.1, the pair
the release hub's image `ghcr.io/pineforge-4pass/pineforge-release:1.0.1`
carries. Since v1.0.0 no file under `src/`, `include/`, `cmake/` or
`examples/`, no CMake file and nothing under `docker/` but its README changed:
the library, the then-current C ABI (`PF_ABI_VERSION` 4, which was unchanged), the native C++ API, the script ABI <!-- verified HEAD -->
epoch `engine_script_run_v19` and its state-hash values, and the JSON report
keys of `docker/run_json.py` (`metrics.equity.sharpe_tv` / `sortino_tv`
included) are v1.0.0's. The GitHub release attaches the three prebuilt
tarballs, `pineforge-v1.0.1-linux-x86_64.tar.gz`,
`pineforge-v1.0.1-linux-aarch64.tar.gz` and
`pineforge-v1.0.1-macos-universal.tar.gz`, each with a `.sha256`.

- **Why a release.** From 1.0.0 the engine and pineforge-codegen release one
  version number, and codegen 1.0.1 fixes C++ that did not compile and a value
  that came out silently wrong (its
  [changelog](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/main/CHANGELOG.md)).
  Regenerate strategy C++ with codegen 1.0.1 and relink it against v1.0.1's
  headers and `libpineforge.a`: the pair changed, though no ABI number did.
- **Documentation.** The README, the docs pages and this changelog describe
  the v1.0.0 release (#309). The docs no longer point at the retired Python
  `pineforge-live` runtime; the native `pineforge-live` runner in `runner/`
  replaces it (#310).

## 1.0.0 — 2026-09-30

The first stable release under semantic versioning. From it on the engine and
pineforge-codegen release one version number, and the only supported pair is
the same version, prerelease included: engine v1.0.0 pairs with
pineforge-codegen 1.0.0, the pair the release hub's image
`ghcr.io/pineforge-4pass/pineforge-release:1.0.0` carries. The GitHub release
attaches the prebuilt static libraries, headers and CMake package for three
platforms, `pineforge-v1.0.0-linux-x86_64.tar.gz`,
`pineforge-v1.0.0-linux-aarch64.tar.gz` and
`pineforge-v1.0.0-macos-universal.tar.gz`, each with a `.sha256`
(docs/pages/install.md).

The release candidate v1.0.0-rc.1 (bb9ec14f) came out the same day. v1.0.0
(5718c5dc, whose only change is `VERSION`) is built from main 133f5714, the
one commit after the candidate (#308). That commit fixes a CI flake of
`test_adapter_lookup_index_scaling`, which now times its two tapes in turn, in
user CPU; lets CI skip its proof jobs on a documentation-only change
(`scripts/ci_docs_only.py`), as docs/ci.md, CONTRIBUTING.md and AGENTS.md now
say; and refreshes the benchmark, re-measured at engine 35db01c8 against
PyneCore 6.10.3 on an AWS c7a.8xlarge, with README.md's figures. No file under
`src/`, `include/`, `cmake/` or `examples/`, and no CMake file, changed
between the candidate and the release.

The notes below are the notable changes since v0.13.1 (2026-09-06). Development
builds from 439bd520 until the candidate read `VERSION` 0.14.0, a version that
was never tagged.

### What 1.0 means

- **The kernel runs without any Pine adapter.** A C++ host
  (`NativeStrategyHost`, `<pineforge/native_host.hpp>` and the native headers)
  or a C host (`<pineforge/native_c_api.h>`) drives the execution kernel that
  generated PineScript strategies run on: batch and stream runs, the native
  request vocabulary, margin and liquidation, risk limits, FX conversion, the
  per-bar broker-state hash and the report. Every build also installs that
  kernel alone, `libpineforge_kernel.a` (`PineForge::kernel`, #257), and
  `-DPINEFORGE_BUILD_SOURCE_LAYER=OFF` builds the kernel alone (`libpineforge.a`
  then holds exactly its objects); `examples/native` holds 18 Pine-free hosts
  (16 C++, 2 C) that run as CTest rows under `-DPINEFORGE_BUILD_EXAMPLES=ON`.
- **Pine is an adapter over that kernel.** The Pine source layer was cut out of
  `BacktestEngine` (#253), and generated Pine execution was lowered onto the
  native kernel, retiring the legacy loop (#254). Its host
  (`PineStrategyHost`) and headers live under `include/pineforge/source/`.
- **From 1.0.0 the version number promises something:** the C ABI, the
  native C++ API, the script ABI epoch and its state-hash values, the 1.0
  C-surface boundary and the pairing with codegen, as the
  [public contract](docs/pages/public-contract.md) states.

### Breaking changes: what a 0.x user must act on

- **C ABI version 4.** `PF_ABI_VERSION` was 4 in 1.0.0 (0.13.1: 3). `pf_report_t` <!-- verified HEAD -->
  appends `broker_state_hash` and `broker_state_hash_len`, and it is
  caller-allocated, so a mirror built for ABI 3 under-sizes it: update FFI
  mirrors and check `pf_abi_version() == PF_ABI_VERSION` before a run
  (439bd520, d9b80809). No `PF_API` function was removed or renamed; `pineforge.h`
  declares 39 more (71 against 0.13.1's 32) and `native_c_api.h` adds the
  native host API.
- **Two C fields renamed.** `pf_equity_stats_t::sharpe_tv` / `sortino_tv` are
  `sharpe_monthly` / `sortino_monthly`, at the same offsets (48 and 56); the
  old spellings, kept as deprecated aliases during development, are removed
  for 1.0. Rename them in C code and in ctypes or Rust mirrors. The JSON
  report keys stay `sharpe_tv` / `sortino_tv`. Development builds' C++
  `exit_legs::Domain::Coof` / `MagnifierCoof` are likewise gone; the
  enumerators are `FillRecalc` / `MagnifierFillRecalc`, with the same values.
- **Regenerate and relink every generated strategy.** The C++ a generated
  strategy compiles against now carries the script ABI epoch
  `engine_script_run_v19` (an inline namespace 0.13.1 did not have), so an
  object built against 0.13.1's headers does not link. Transpile with
  pineforge-codegen 1.0.0, the release that pairs with this one (its 0.10.4
  predates the epoch), and rebuild; from 1.0.0 on the pair is the codegen
  release of the same version. `PF_ABI_VERSION` equality alone does not make
  a pair.
- **State hashes are new, and v19's.** The broker-state hash, the per-bar hash
  rows, the stream fingerprint and the native continuation hash did not exist
  in 0.13.1; their values are the v19 epoch's as 1.0.0 computes them (#282,
  #283, #284, #286, #289; #294, #295 and #297 fold new source-layer state
  where a run sets it), and a value recorded by an earlier development build
  is not comparable. From 1.0.0 their recipe stays fixed for all of 1.x.
- **Event retention defaults to a window.** `NativeRunSpec::event_retention`
  defaults to `NativeEventRetention::Window`, which keeps the command journal
  only until every reader has consumed it (#283). A C++ host that reads the
  whole run's events after the run sets `Full` (or `Commands`). A C host that
  does not send the retention word keeps `PF_NATIVE_EVENT_RETENTION_FULL`.
- **`-ffp-contract=off` reaches consumers.** The CMake package hands it to
  every translation unit that links `PineForge::pineforge` or
  `PineForge::kernel` (#282); 0.13.1 compiled the library alone with it. A
  build outside CMake compiles generated strategy code with
  `-ffp-contract=off` itself (docs/pages/integration-cmake.md). The package
  also hands every Clang-compiled consumer `-fbracket-depth=1024`, so the
  deeply nested C++ codegen emits for deep Pine compiles; a Clang build
  outside CMake adds that flag itself.
- **One header moved.** `<pineforge/pine_float_compare.hpp>` is now
  `<pineforge/source/pine_float_compare.hpp>`, a source-layer header
  (e71e589c); new code includes `<pineforge/ta_compare_band.hpp>`. A
  kernel-only build installs neither `include/pineforge/source/` nor
  `include/pineforge/compat/`.
- **CMake pins move to 1.** The package's version file is
  `SameMajorVersion`, so `find_package(PineForge 0.N ...)` does not find a 1.x
  install: pin `find_package(PineForge 1.0 REQUIRED)`
  (docs/pages/integration-cmake.md).
- **Versions may carry a prerelease.** `VERSION` is `X.Y.Z` or `X.Y.Z-rc.N`.
  `PINEFORGE_VERSION_STRING`, `PineForge_VERSION` and `pf_version_get()` stay
  numeric; the full version is `PINEFORGE_VERSION_FULL`, the package's new
  `PineForge_VERSION_FULL` and `pf_version_string()`, so
  `find_package(PineForge 1.0.0 EXACT)` also accepts `1.0.0-rc.N`. The CMake
  smoke consumer (`cmake/smoke_consumer`) prints `pf_version_string()`.

### What a native host must handle

- **An unrepresentable quantity is a refusal, not a failed run.** A request
  the settlement cannot book exactly in binary64 (a close that would leave a
  sub-ulp rest, an opening a surviving dust lot absorbs) is refused with
  `MatchRejectReason::UnrepresentableQuantity` (C
  `PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY`, 10) and the run goes on.
  Handle it where you handle the other match rejections (#289).
- **Quantity tolerance is opt-in.** `NativeRunSpec::quantity_tolerance` (C:
  the sixth `pf_native_run_spec_ext_v1` layout, flag
  `PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE`) lets a close within that distance
  of a FIFO lot boundary end on it; leave it unset and nothing changes. On a
  quantity grid, a whole-scope `ScopeFraction` and a close of one lot's own
  size are on the grid (#289).
- **OCA groups never stop a run on binary64 dust.** A sibling deduction too
  small to move the sibling's units is absorbed and recorded with a zero
  deduction (#289). A sibling re-priced with `ReplaceOptions::keep_handle`
  inside a group no longer fails the run when another member fills; the run
  records what a plain replace records. On a quantity grid, a request whose
  pending group deduction its units absorb settles in one fill, so a
  whole-scope close closes its lot whole.
- **Aggregated runs count script bars.** When the script timeframe aggregates
  the input, `NativeCoordinate::interval_index` and every lot, trade-row and
  metric index are script-bar indices; read the input slot from
  `NativeCoordinate::input_interval_index` (#289).
- **Report points at the host's cadence.** Under
  `NativeReportPolicy::KernelRecordedAtHostMarks`, a C++ host calls
  `NativeStrategyHost::mark_native_report_point` from its own callbacks; it
  returns `false` outside such a run. The C surface has no such call (#289).
- **Final calendar buckets calculate.** A batch, or `stream_end(true)`,
  calculates its last pending script bucket when that bucket's last input
  reached the session close, so the final daily bucket of an hourly feed now
  calculates; warmup and `stream_end(false)` still carry it (#289).
- **A new margin check kind.** On a continuous intrabar path
  (`IntrabarPath::lower_tf` with its default `ContinuousSegments`
  eligibility) the kernel checks the margin model at every later sample of
  the bar, at that sample's price:
  `NativeMarginCheckKind::IntrabarSample` (C
  `PF_NATIVE_MARGIN_CHECK_INTRABAR_SAMPLE`, 4). A requirement hook sees it; a
  host that switches on the kind must handle it.
- **A current execution refuses a request bound to a host roster.**
  `execute_current` on a request whose owner is a host roster (`BindCohort`)
  answers `NativeCurrentRefusal::UnsupportedRequest` (C
  `PF_NATIVE_REFUSAL_UNSUPPORTED_REQUEST`, 5) before its point is taken; the
  request stays queued and fills at the next match like any queued close.
  When the roster held a live lot it used to fail the run. To close a
  cohort's lots at once, bind the request to its openings (`BindOpenings`).
- **The post-fill margin check measures the fill's own segment.** The
  kernel's `AfterApplied` margin point measures from the waypoint a fill was
  reached on the way to, with the fill price as that point's mark, so a limit
  or stop filled on the way to a bar's extreme is checked at that extreme on
  its own bar. A host with a margin model can book a margin call a bar
  earlier than before; a requirement hook sees that point.
- **Two C++ calendar queries.** `NativeStrategyHost::native_aggregates_input_bars()`
  says whether the run's script bars are buckets the kernel gathers from its
  input bars, and `native_calendar::native_civil_date` / `native_civil_days`
  convert between days since the epoch and a civil date. Neither has a C
  spelling (the 1.0 C boundary table).
- **The C callback table's marker must be zero.** A C host built against the
  current `pf_native_callbacks_v1` leaves its trailing `reserved1` at 0:
  `strategy_native_host_create_v1` returns NULL for any other value. Tables of
  the three earlier published lengths keep working (#289).
- **A script bar's session facts are read at its own label.**
  `NativeCoordinate::in_session`, `opens_session_day` and
  `closes_session_day` read a bar at its label, or at its interval's first
  eligible instant when that is later, never at an earlier instant of its
  interval: on an extended-hours intraday chart the bar after the regular
  close is out of session and the regular day closes on its last regular bar,
  as TradingView flags them. No hash or layout moves (#293, 962960b3).
- **A calendar bucket completes once.** A day, week or month bucket closes on
  its period's last input bar, and a later bar of the period merges into it
  without completing it again: a week holding a session its template does not
  declare (such as a weekend session) completed again on each of that
  session's bars. With a daily feed installed, a day whose session opens
  late -- after the day stamp and before its scheduled close -- starts the
  intraday grid of every width at that open (`native_late_day_opens`,
  `TimeframeAggregator::set_native_day_opens`,
  `NativeDayPartition::late_opens`) (#296, 7239ab37).
- **A daily feed dates the day bars it covers.** When an intraday input
  aggregates into "D" script bars and a daily feed is installed (the feed
  store's, or a declared series' authoritative bars), each daily stamp labels
  the D bar holding the session instant it covers, so a bar is labelled at its
  daily stamp, not at the later session open. Only the
  label moves; the bar's span, closes and values stay the calendar's
  aggregate. On a 1D script a C host's `pf_native_decision_v1`
  `session_day_ordinal` is the trading date of the bar's first in-session
  instant when that is later than its label (#298, 35db01c8).

### New C ABI exports

- **Another symbol's data for `request.security`.** `strategy_set_symbol_feed`,
  `strategy_set_symbol_feed_column`, `strategy_set_symbol_facts` and
  `strategy_set_recorded_series`, each behind its own `PINEFORGE_HAS_*_V1`
  probe, install another symbol's bars (each with its own close), their named
  columns, the symbol's `syminfo` facts and recorded request series before a
  historical run. A `request.security` of another symbol then runs on that
  symbol's bars in the requested context -- history, TA, `bar_index`,
  `time_close` and `syminfo.*` are the requested symbol's -- where only the
  run's own symbol was addressable; pineforge-codegen 1.0.0 lowers
  such a site (its b8197fcf). An invalid symbol reads `na` under
  `ignore_invalid_symbol` and stops the run without it, a symbol with no feed
  stops the run naming it, an aggregated chart is refused, and a feed or
  series installed with `n == 0` reads `na`. Each setter answers -1 during a
  run or on a host with no source layer, and `stream_begin()` fails while a
  symbol feed or a recorded series is installed. A C++ host installs another
  instrument's bars with `NativeRunSpec::instrument_feeds` and reads them
  through a `NativeSeriesSource::InstrumentFeed` series; neither has a C
  spelling (#292, 7f807b96).
- **`strategy_declares_bar_magnifier`.** A strategy whose `strategy()` call
  declares `use_bar_magnifier = true` exports it (it returns 1; every other
  `.so` lacks the symbol), so a host can run the script on a finer input with
  the magnifier on, as TradingView backtests it (#294, 74491fa1).

### Behaviour that moves results against 0.13.1

These change a strategy's trades or report values; each commit states the
TradingView behaviour it matches.

- Pine v6 `strategy()` defaults are TradingView's current ones: a v6 script
  that omits `initial_capital`, `default_qty_type` or `default_qty_value` runs
  with 100000, `strategy.percent_of_equity` and 100 (100 whatever the type:
  100 contracts under `strategy.fixed`, 100 of the account currency under
  `strategy.cash`), which pineforge-codegen 1.0.0 (78715160, after its
  v0.10.4) declares in the generated constructor. Code generated by an earlier codegen and a hand-built
  `PineStrategyConfig` keep 1000000, `strategy.fixed` and 1. To keep a v6 script's old sizing, declare
  the three in its `strategy()` call and transpile it again.
- `str.tostring` / `str.format` render numbers by the rule TradingView's tapes
  pin (3872c46a, #287).
- Exact quantities: a Transact that crosses the book is charged exactly its
  units, a close that spans lots and ends inside one exactly its request, and
  a close whose binary64 sum reaches its request exactly at a lot closes that
  lot whole (deb344b1, 99cf9252, 1e9e0761; #287).
- Indicators: `ta::ALMA` takes the floor input, `ta::KC` / `ta::KCW` take
  use_true_range, KC's middle band is its source's EMA on every bar,
  `ta::AnchoredVWAP` restarts on a caller-supplied anchor, and
  `ta::PivotPointLevels` computes an anchored period's pivot levels
  (f2ae16c7, de612473, 24c173ed, be41c1bb, 1eef78eb; #281); the six-argument
  `ta::pivot_point_levels` overload computes every type (adb8f2b6, #287).
- `ta.supertrend` runs Pine's reference from bar 0: its direction is 1 while
  the ATR warms up and its line is 0 on bar 0, where both read `na` until the
  ATR was valid, and a recalculated bar advances its ATR once.
  `ta.percentile_nearest_rank` and `ta.percentile_linear_interpolation` keep
  TradingView's persistent window, so an `na` in it no longer upsets the
  order; linear interpolation reads rank p/100 × n − 0.5 (25 % of
  {20, 30, 40, 50} is 25, not 27.5); `ta.percentrank` reads an `na` value or
  an all-`na` lookback as 0. `color.t` reads a whole transparency back as set
  (`color.new(c, 90)` read 91), and `color.red`, `blue`, `black`, `yellow`,
  `silver` and `teal` are Pine v6's (#F23645, #2962FF, #363A45, #FDD835,
  #B2B5BE, #089981) (#295, 9e6196ca; #297, 0411892c).
- Sessions: `session.isfirstbar` / `session.islastbar` are the kernel's
  session-day facts, a session ends at the session day, and an aggregated
  chart and a stream's realtime bar read `session.islastbar` as TradingView
  does (c68fab7e, b531a8d9, 8b843499, be19463d).
- `session.ispremarket` / `session.ispostmarket` read every window of the
  session: pre-market runs from 04:00 to the session day's first open and
  post-market from its last close to 20:00, a break between windows is
  neither, and an overnight or 24-hour session has neither; they read the
  in-market predicate's day list. On an extended-hours chart
  `session.isfirstbar` / `session.islastbar` mark the chart's session day, its
  pre- and post-market bars included, and `session.isfirstbar_regular` /
  `session.islastbar_regular` the regular session's, which
  pineforge-codegen 1.0.0 reads (its fdcdcbb9); the two pairs were one
  (#293, 962960b3; #295, 9e6196ca).
- `time()` / `time_close()` and the session predicates read a session
  argument as TradingView does: each `HHMM` is minutes after midnight,
  unchecked, so a `"0000-2400"` window, which was skipped, is the whole day; a
  session of several windows and no day list trades Monday to Friday, and a
  day list filters each window by its session day; under a D, W or M
  timeframe the bar is the session's own day, week or month in its timezone
  (the explicit one, else `syminfo.timezone`), and under an intraday one the
  bars are cut from each window's open; `time_close("D")`, `("W")` and
  `("M")` are the exact boundary, not one millisecond before it; a 24-hour
  session's day runs wall clock to wall clock across a daylight-saving
  switch. A D, W or M chart bar's `time_close` is its period's last traded
  close, and an intraday chart bar's closes on its session's grid. Exchange
  holidays and early closes
  are not modelled (#295, 9e6196ca).
- Pine v6's `time()` / `time_close()` with `bars_back` and
  `timeframe_bars_back` read another bar through
  `PineStrategyHost::pine_time_offset`, which pineforge-codegen 1.0.0
  lowers them onto (its 70c2b4af; 0.10.4 ignored both arguments and read the
  current bar's time): a
  past bar from the chart's history, a bar ahead from the input the run holds
  and then the symbol's session calendar, closed days included, and a
  timeframe's bar stepped on that calendar (#297, 0411892c).
- A margin call never revives an exit the script cancelled (4b00da92, #287),
  whether the exit was live, dormant, or a gapped stop a declined reversal
  had parked for the next margin call (#289).
- Margin: a leveraged position (margin below 100 %) is checked on the rest of
  the bar its fill was on, from the fill to the extreme it was heading for
  (the low for a long, the high for a short), so its margin call lands where
  TradingView books it, not a bar later or never. This holds for an opening
  and for an add to a carried position, under `process_orders_on_close` and
  `calc_on_order_fills` too; a timestamped FX curve keeps its own schedule. A
  default `percent_of_equity` stop entry sized above 100 % keeps the quantity
  it was sized at when placed (at the signal close, or at the snapped stop
  level when not yet marketable), as TradingView does; it was re-sized at the
  fill. A gap-open stop entry's margin slice is sized by the rule every other
  margin call takes, its one-contract minimum included. Under the bar
  magnifier, the margin call of a leveraged long, or of a short at any margin,
  lands at the first lower-timeframe price that crosses its line, and again at
  each later one that crosses the reduced position's line, under
  `calc_on_order_fills` too and, for a long, under `process_orders_on_close`.
  A margin call books the nearest tick of the price it fired at, as
  TradingView's market fill does; stop and limit fills keep their directional
  rounding.
- Margin at placement and fill: an add to a position of its own side is
  judged on its combined margin with no lot of slack, and a default
  `percent_of_equity` add is dropped at placement when that exceeds the
  equity; a bar's same-side market entries from flat all fill, and adds
  placed on a held position are each judged beside the position held when
  they were placed, the grown book then called once after the last fill, four
  times its lot-floored shortfall; a default-size reversal of a position
  opened at the same open must fit with that position still margined (without
  slippage); a default `percent_of_equity` short with slippage opens from flat
  only while its units fit the equity at the signal close's tick; an
  explicit-quantity market buy from flat is costed at its signal close's tick
  plus its slippage; under `process_orders_on_close` a gapped default-size
  stop entry the equity cannot pay for at the open is refused and gone; and a
  percentage of equity floors the order's money, not the equity rounded first
  (#294, 74491fa1; #295, 9e6196ca; #297, 0411892c).
- Margin calls: a `process_orders_on_close` short is margined at its signal
  close, a carried one is called on its path before the script runs, and a
  commissioned opening at the next open; a slipped market short's opening
  call, and the call on a bar's market adds to a long, are sized at the print
  the fill slipped from; a call the bar's close owes is taken there after the
  script, a `strategy.close_all` placed on that bar keeping its size, and
  `strategy.cancel_all` withdraws it, the call then placed again behind the
  script's orders; on whole-unit lots a call is followed by TradingView's
  one-unit follow-ups, a sub-unit restore takes its unit only where that unit
  restores the book at its fill, and a short slipped on whole lots is checked
  at every point of its bar's path; a call that closes several lots of a long
  takes the broker's follow-up, and under a percent commission any call is
  followed and an explicit-quantity short is checked from its entry bar's
  opening print; under `process_orders_on_close` a one-lot full-margin long's
  one-unit money call no longer depends on `pyramiding`; a `qty_percent` exit
  sizes on its entry's filled quantity, the units margin calls took included,
  and after a call the exits share what remains in the order they were
  created (#294, 74491fa1; #295, 9e6196ca; #297, 0411892c).
- A trailing `strategy.exit` placed while its entry is still pending starts
  its running best at the activation, as TradingView's does; on TradingView's
  tapes it exited 1 to 24 bars late.
- `calc_on_order_fills`: after a resting order fills at its own level on a
  bar's high or low, the orders its recalculation places act from that point,
  as TradingView does: a market order, a `strategy.close`,
  `strategy.close_all` or a market `strategy.order` fills there, and an exit
  stop the price has already passed fills there. An exit limit placed on such
  a fill at the bar's first extreme is live at its own level on the leg to
  the second; it was forced onto the second extreme. An order an earlier fill
  of the same bar pushed onto that point still moves on -- to the other
  extreme from the first, to the close or the next open from the second --
  and a fill booked at an off-grid extreme's tick counts as a fill at that
  extreme. Under the bar magnifier, a market order placed after such a fill
  at an intrabar's second extreme fills there too.
- `calc_on_order_fills`: what the recalculation of a fill inside a leg of the
  bar's path places, cancels or closes acts from the end of that leg -- an
  entry already executable fills at the next extreme's print, a close fills
  there with or without `immediately = true`, and after a cancel or a full
  close an exit the rest of the leg reaches still fills at its level; every
  exit one path point triggers fills there before that point recalculates; an
  exit re-issued unchanged keeps resting at its level, and a resting entry's
  bracket stop re-issued at its level stays live there; an exit stop through
  the first open fill, or an exit limit at or through the open print, that the
  fill's recalculation places fills there on the entry bar, and one a later
  open fill's recalculation places is live from the bar's first extreme; after
  a fill forced onto a leg's end the recalculation's priced entry is live from
  TradingView's next fill point, with the bar magnifier the next point of its
  intrabar path; and `timeframe.change()` compares every calculation of a
  recalculated bar with the bar before it. A `strategy.close` /
  `strategy.close_all` with `immediately = true` that the bar's calculation
  executes is final for the bar: no recalculation follows it, and an entry
  sent behind it fills at the next open (#294, 74491fa1; #297, 0411892c).
- `process_orders_on_close`: a stop entry whose stop the placing bar's close
  already reached, and the bar's only entry marketable there, fills at that
  close (slippage applied), on the chart, an aggregated chart and under the
  bar magnifier, and so does one placed while the position still holds the
  other side, once a `strategy.close` on the same bar has closed it; each
  filled at the next open. Such an entry placed again at the close of the
  bar whose `strategy.exit` limit closed the previous one keeps the fresh
  bracket it was placed with; the previous bracket's fill withdrew it at the
  next open, and the position ran on without an exit. A limit entry placed at
  a bar's close fills at that close when the close's tick reaches its level,
  with or without `calc_on_order_fills`; one only the bar's range reached
  still fills on the next bar's touch. It filled a bar late.
  An add can no longer exceed `pyramiding` because an opposite entry was
  resting from an earlier bar. The corpus probe
  `order-deferred-flip-pooc-cross-bar-01` now books all 792 of its
  TradingView tape's trades as TradingView does.
- `process_orders_on_close`: the close fills the calculation's market orders
  first, then the priced adds and reversing limits its tick reaches, and then
  decides every exit the calculation placed against that tick, the exits
  placed with the entry that just filled included (a stop fills slipped, a
  limit unslipped, at most one leg per exit order); an entry the script calls
  after a same-pass `strategy.close_all` or whole-position `strategy.close`
  is judged against the position the close flattens; a bracket placed after
  the close's paired entry survives that flat; an exit re-issued while its
  entry holds no lot is that entry's new exit; and a default entry takes the
  sizing its bar's margin call revised (#294, 74491fa1; #297, 0411892c).
- An aggregated chart under the bar magnifier dates every fill at its chart
  bar's open, as TradingView does.
- The bar magnifier walks TradingView's own intrabars, built from the finer
  feed you supply (`input_tf` finer than the chart): the intrabar timeframe
  is TradingView's table's (a 15-minute chart walks 2-minute bars, 30 minutes
  5, 1 hour 10, 4 hours 30, a daily chart hourly bars), each intrabar starts
  on the session day's grid and belongs to the chart bar that holds its last
  minute, and the chart bar's own open and close are fill points. Stops,
  limits, margin calls and `calc_on_order_fills` refills fill where
  TradingView's magnified broker fills them. A 1- or 5-minute chart needs
  10- or 30-second bars, which a 1-minute feed cannot build, so it still
  walks its input bars; an exchange-listed daily chart's bar is still the
  aggregate of its minutes, where TradingView prices it from its daily feed.
- A lower-timeframe bar (`IntrabarPath::lower_tf`) with a leg of zero length,
  such as an open at its own low, is walked through its own four turning
  points, and a bar with volume 0 at a single price is one point, so margin
  checks and fills see only prices the bar printed, where the sampler filled
  in a price the bar never printed.
- A closed trade's run-up and drawdown (`strategy.closedtrades.max_runup` /
  `max_drawdown` and the report's columns) come from the kernel's per-lot
  sampler for Pine strategies, as for every other host. In 19 corpus probes
  the excursions of 335 trades move: 324 now equal TradingView's and 11 are
  closer.
- Under FIFO closing, a default `strategy.exit(from_entry)` reserves its own
  entry's quantity, oldest lots first, not the whole position, as
  TradingView does; where it closed lots of other entries, the trade rows
  split differently.
- The `strategy.exit` orders of one entry queue in the order they were
  created: a re-issue keeps its place and a later exit gets only what the
  earlier ones leave, so of two exits without `qty` only the first created
  fills; exits for every entry (`from_entry = ""`) armed before the position
  opens queue alike. An exit whose entry has neither an open trade nor a
  waiting order is void and does not wait for a later entry of that id. A
  `from_entry = ""` exit without a quantity sizes on the whole position when
  it fills, the lots a later add opened included. A percentage exit keeps one
  quantity step on a fractional lot grid too. A priced exit that fills on the
  bar a market add of its own id opened covers that add only when its own
  fill closed an older lot of that id, and a `qty` exit of an entry a same-bar
  reversal is still placing waits for that entry to open (#294, 74491fa1;
  #297, 0411892c).
- `strategy.close(id)` without `qty` sizes from TradingView's close ledger,
  the units entered under `id` that no fill has booked yet, with or without
  `process_orders_on_close`: every fill that reduces the position books the
  ledger (a close against its call site's first id, an exit against its
  `from_entry`, anything else oldest first), what an id cannot cover spills
  over the other ids' units in fill order, a call site's later calls on a bar
  re-size its one order, and a call whose id has nothing left places nothing
  (#294, 74491fa1).
- A `percent_of_equity` default quantity under a cash commission sizes from
  `strategy.equity`, with the open entries' fees charged, and keeps back the
  fee its own order pays, as TradingView does: per order
  `floor((pct × equity − fee) / (price × point value))`, per contract
  `floor(pct × equity / (price × point value + fee))`. It used to size too
  large. The corpus probe `order-percent-equity-cash-commission-01` now books
  355 of its tape's 366 quantities within TradingView's 0.0001 cell (none
  before).
- `strategy.netprofit` and `strategy.equity`, and so
  `strategy.netprofit_percent` and `strategy.openprofit_percent`, charge the
  entry fees the open lots have paid, as TradingView does; `strategy.openprofit`
  stays gross. A script that sizes from `strategy.equity` with a commission
  declared and a position open sizes smaller. `PineStrategyHost::current_equity()`
  and `net_profit()` read so, `closed_trade_equity()` keeps the old figure,
  and `BacktestEngine`'s accessors, the report and the C ABI do not change
  (#297, 0411892c).
- Reversals and same-bar entries: an entry reversal voids the reversed
  side's `from_entry = ""` exits, and under a declined reversal such an exit
  stays the held position's; at Pine v6's all-in defaults a
  `strategy.close_all` placed after a reversal entry belongs to that
  reversal, and a protective stop the open is already through fills there
  when the open declines the reversal (#294). Opposite entries marketable at
  one fill point from flat fill in TradingView's order -- buy market, buy
  stop, sell market, sell stop, buy limit, sell limit -- the later one a
  single transaction of its own quantity plus the pending market's, admitted
  at the signal close without its commission and dropped past the equity,
  under `pyramiding`, `process_orders_on_close` and `calc_on_order_fills` too;
  same-side lots at one point fill market, then stop, then limit (#294); a
  flat pair of opposite fixed-quantity market entries over the equity keeps
  only its earlier call (#297). At one opening price, outside
  `process_orders_on_close` and `calc_on_order_fills`, the market orders fill
  before the buy limit entries the open reached, lowest limit first, and a
  same-bar re-issue of a reversing market entry moves only its own quantity
  (#294). A pending limit entry does not count against `pyramiding`, and a
  flat limit entry of a fixed default quantity is checked against the equity
  at every call (#294). A default all-in entry on whole lots whose units cost
  more than the equity rounded to ten significant digits is dropped from flat
  and keeps only its closing leg as a reversal, whatever the next open does
  (#297) (74491fa1, 0411892c).
- `strategy.margin_liquidation_price` reads `na` when margin calls are
  switched off (`set_margin_call_enabled(false)`, which TradingView has no
  counterpart for); it used to return a price.
- A `ta.*` call whose length is neither a constant nor an input compiles and
  computes as TradingView does, with pineforge-codegen 1.0.0
  (29bfd210, after its v0.10.4; it refused every such call): a simple length -- fixed for the run, such as one derived
  from `syminfo` or chosen by an input -- gives exactly the constant length's
  answers; a series length re-windows `ta.highest`, `ta.lowest`,
  `ta.highestbars` and `ta.lowestbars` at every call; `ta.supertrend` keeps
  the factor of its first execution. A length of 0, a negative length or
  `na` stops the run on the bar TradingView stops it. A series length for `ta.sma`
  and the other window averages is still refused, and one for `ta.rma`,
  `ta.ema`, `ta.rsi`, `ta.atr` and the others TradingView refuses too.
- A `request.security` of a timeframe finer than every feed the run was given
  (a "5S" request beside a 1-minute feed) reads `na` on every bar, as
  TradingView reads a timeframe it holds no bars of, instead of stopping the
  run with "requested timeframe '5S' is finer than input '1'"; supply bars of
  that timeframe to read values. A chart fed only its own bars still refuses
  it, so a caller can retry with a finer feed.
- A `request.security` of a finer timeframe with `lookahead_on` reads the
  requested bar that opens at or before the calling bar's time, also when
  daily bars are stamped inside the session's break
  (#294, 74491fa1). An N-day timeframe (`"2D"`, `"8D"`) groups the symbol's
  trading dates N at a time from each year's first, where it read one day;
  and on a D, W or M chart stamped in its session's break a request of
  another symbol reads the chart bar's own period (#297, 0411892c).
- A daily run with an auxiliary feed no longer stops on a session held after
  the regular close, with "native chart feed trading-period identities must be
  unique and strictly increasing with an auxiliary security feed"; each such
  bar keeps its own slice of the auxiliary bars.
- `strategy.risk.max_intraday_loss` does not count a fill at the day's first
  tick -- a carried order closing a position at that open -- as the day's
  loss (#294). A script's own `strategy.risk.max_intraday_filled_orders`
  counts as TradingView does: an entry `pyramiding` turns into a no-op is no
  fill, a `strategy.close` that fills is one, the cap's close for a
  `process_orders_on_close` fill is taken at the next open, and a close's
  slot passes to an opposite entry only when the script placed that entry
  before the close (#295). The corpus probe `cap-gatekeeper-intraday-risk-01`
  now books all 302 of its TradingView tape's trades exactly (#294,
  74491fa1; #295, 9e6196ca).
- A higher-timeframe series completes each calendar bucket once: a requested
  weekly series no longer advances again on the bars of a weekend session its
  template does not declare, and with the daily feed installed a late-opening
  day starts its intraday buckets and its intraday `time()` and
  `timeframe.change()` readings at its open (#296, 7239ab37). A daily chart run
  magnified on a finer feed dates its bars and orders by the installed daily
  feed's stamps, not by the session's open (#298, 35db01c8).
- A `strategy.entry` quantity of +Infinity or -Infinity trades the strategy's
  default quantity, as `na` does on TradingView (#297, 0411892c).

### Performance

- A `calc_on_order_fills` strategy that draws labels, lines, boxes or
  linefills no longer slows down with every drawing it has made: the
  checkpoint of the script's state each fill recalculation takes shares the
  drawings between its copies instead of copying all of them, so the run's
  time grows with its bars, not with their square. What it books and draws
  does not change.

### Reports and tools

- The run's provenance -- the `strategy` block of `run_strategy.py
  --fingerprint-json` and of the Docker image's `fingerprint` -- records the
  `strategy()` values the generated constructor declares (capital, order size
  and type, commission, slippage, pyramiding, `process_orders_on_close`, the
  close-entries rule), then the run's overrides. It recorded the defaults for
  every script, so a fingerprint of a run whose script declares other values
  changes; the trades do not.
- `run_strategy.py` installs a strategy's pinned request data when
  `PINEFORGE_REQUESTS_ROOT` is set and `<root>/<strategy directory
  name>/requests.json` exists: the manifest (`pineforge-probe-requests/v1`)
  names other symbols' feeds, recorded tapes and symbol facts under that
  directory's `files/`, each checked against its sha256, and the run's
  provenance records each feed's and tape's key, sha and length and the
  manifest's sha. A malformed manifest stops the run before any engine call,
  and `--runner docker` refuses one; unset, the run is what it was (#292,
  7f807b96).
- `run_strategy.py` runs a strategy that declares `use_bar_magnifier = true`
  magnified, as TradingView backtests it, on the 1-minute feed
  `PINEFORGE_RUN_MAGNIFIER_FEED` names (held to
  `PINEFORGE_RUN_MAGNIFIER_FEED_SHA256` when set) unless
  `runtime_overrides.bar_magnifier` is false: on an intraday chart coarser
  than 1 minute, and on a daily chart whose daily bars that feed rebuilds
  exactly (the chart's own bars then date the days). Weekly, monthly and
  multi-day charts, a run with an auxiliary `request.security` feed and one
  with no feed log `declared-not-run`; `--runner docker` never reads the
  declaration (#294, 74491fa1; #298, 35db01c8).
- On a strategy directory whose `metrics.json` records TradingView's returned
  range, `run_strategy.py` opens the engine's window on TradingView's first
  bar when the loaded feed starts there, so an order placed before
  TradingView's first entry can make it; the rows it reports keep their
  window. It declares `syminfo.mincontract` from `PINEFORGE_VERIFY_QTY_STEP`
  when that is a positive finite number and the strategy declares none
  (`--runner docker` passes no `syminfo` metadata) (#294, 74491fa1).
- `scripts/symbol_calendar.py` writes a `pineforge-symbol-calendar/v1`
  document of a symbol's session days from a TradingView tape, and
  `run_strategy.py` hands the run's symbol the calendar
  `PINEFORGE_RUN_SESSION_CALENDAR` names (held to
  `PINEFORGE_RUN_SESSION_CALENDAR_SHA256`; another symbol's is refused) as
  `syminfo` metadata. The Pine host installs it
  (`PineStrategyHost::set_symbol_calendar`) and reads the bar after the
  current one from it -- `time()` / `time_close()` with a bar ahead, a
  timeframe's bars stepped, `session.islastbar` and
  `session.islastbar_regular` -- holidays included, and the fingerprint
  records it (`runtime.session_calendar`) (#298, 35db01c8).
