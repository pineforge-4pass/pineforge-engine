# Lessons: from the first run to a strategy of your own {#lessons}

@tableofcontents

In six short lessons you run a backtest on your own bars, read its report, write a
strategy, change its inputs, run it on finer bars, and then run it live on new bars.

The first five lessons need only [Docker](https://docs.docker.com/get-docker/). Their
commands are for a terminal on Linux or a Mac. For Windows, the page of our image shows
[how to write such commands in PowerShell](https://github.com/pineforge-4pass/pineforge-release#on-windows-and-on-a-mac).
A Mac without Docker has [a page of its own](@ref mac_without_docker). The last lesson needs
Linux.

## Lesson 1: a first run on your own bars {#lesson_first_run}

Make a folder and stay in it for all lessons. Fetch a strategy into it. This one is the
strategy that the [MACD tutorial](@ref tutorial_macd) explains:

```bash
mkdir -p lessons && cd lessons
curl -fsSL -o strategy.pine https://raw.githubusercontent.com/pineforge-4pass/pineforge-engine/main/tutorial/macd/strategy.pine
```

Put your own bars beside it, under the name `ohlcv.csv`. The file can have one of two forms:

- A header row `timestamp,open,high,low,close,volume`, then one row for each bar, the oldest
  first. `timestamp` is the time at which the bar opens, in milliseconds since 1970 (UTC).
  A file of minutes or hours that stamps its bars at their end shows another symbol's prices
  one bar early.
- The file that TradingView writes with "Download chart data", as it is. Show the volume on
  the chart before you export it.

A quotation mark that is opened and never closed would hide every row behind it. One that only
the next cell's mark closes would hide the rows between the two. So the run refuses such a file
and names the line and the column of the mark, unless it stands in the last cell of the file and
hides nothing. It can't see a missing mark if the next cell in marks begins with a comma or a
line end, spaces aside.

Two joined tables can give a file two columns with one name, such as `close`. The run reads the
last one, and refuses the file if the two differ. It names both columns and the first line in which
they do. Take one of them out, or give it another name.

Each row needs a cell for every name in the first line. A download that broke off ends in the
middle of a row, and half a number would be its last close. A price with a comma for the thousands,
such as 1,234.50, makes two cells, and those behind it stand in the wrong columns. So the run
refuses a file with a row that is shorter or longer than the first line, and names the row and both
numbers. The volume may be missing in every row, if its name is the last one. Empty cells behind
the last name do no harm.

`timestamp` has to hold milliseconds. Some exchanges write microseconds, and many programs write
seconds. An exchange can also have changed its unit, so that a file joined from several months
begins in one and goes on in the other. The run refuses such a file, names the first line in the
other unit and says by what you divide or multiply its times. A time behind the year 2099 counts as
one in another unit. So does a whole file whose times lie within seven weeks of 1 January 1970, if
two bars in a row stand a thousandth of their length apart.

Many files of days hold the day alone, as `2025-12-01` or `20251201`. That doesn't say when the bar
opened: the day of a market with trading hours doesn't begin at midnight. So the run refuses such a
file, too, and names its first line. Write the time at which each bar opens, in milliseconds. In
TradingView's own file export the times as UNIX timestamps.

Some price files write a time without a trade as a row of noughts, and a run would trade at that
price. So the run refuses a chart with a price of 0 and names the line. If nothing traded then, leave
the row out. If your market can really trade at 0, as a spread can, say so in `market.json` (below):
`"trades_at_zero": true`. A file with a price below 0 is read as it is.

The open and the close of a bar lie between its low and its high. TradingView's own files have a few
rows where they don't. A chart with such a row is refused, because nobody knows how an order fills in
it. The run names the line and the two numbers. Widen the high and the low so that they hold the open
and the close, or take the row out.

In another symbol's file neither of the two stops the run. The report notes how many such rows the
file has, and the line of the first one. A low above the high is refused in every file, because no
right file has one.

If you have no prices at hand, the first block on
[the image's page](https://github.com/pineforge-4pass/pineforge-release#see-a-backtest)
fetches an example.

Then say which market the bars come from, in a file with the name `market.json`. This one
fits a coin that trades around the clock:

```json
{"type": "crypto", "currency": "USD", "mintick": 0.01, "pointvalue": 1, "mincontract": 0.00001, "session": "24x7", "timezone": "UTC"}
```

`currency` is what the prices are in. `mintick` is the smallest step of the price. Take it from your
market: 0.01 fits a coin of a hundred dollars, and one of 0.02 dollars needs a far smaller step.
`pointvalue` is what one unit earns when the price rises by 1. `mincontract` is the smallest number
of units in an order. `session` holds the trading hours, in the local time of `timezone`. For a
future, a share or a currency pair, copy the line for your market from
[this table](https://github.com/pineforge-4pass/pineforge-release#say-which-market-it-is). If
something is missing, the report warns you with `symbol_facts_by_default` and names what the run
took instead.

All lessons use the same long command. Save it once, as `backtest.sh`:

```bash
docker run --rm \
  -v "$PWD/strategy.pine:/in/strategy.pine:ro" \
  -v "$PWD/ohlcv.csv:/in/ohlcv.csv:ro" \
  -v "$PWD/market.json:/in/market.json:ro" \
  -e PINEFORGE_SYMINFO=/in/market.json \
  "$@" \
  ghcr.io/pineforge-4pass/pineforge-release
```

The container can read your three files but not change them. Later lessons add options behind
the name, as in `bash backtest.sh -e NAME=VALUE`. In PowerShell, write the whole command each
time, with these options after `--rm`.

Now run it:

```bash
bash backtest.sh > report.json
```

The first time, Docker fetches the image. After that the terminal shows three steps, and the
result is in `report.json`:

```text
[pineforge] transpiling strategy.pine ...
[pineforge] compiling strategy.cpp ...
[pineforge] running backtest ...
```

If the run stops, the terminal says where to look:

| The terminal says | What to do |
| --- | --- |
| `error: missing …` | The file that it names isn't in the folder. Docker has put an empty folder in its place: remove that, and put the file there. |
| `[pineforge] transpile error: …` | Something in the script isn't supported. [Lesson 3](@ref lesson_own_strategy) says how to read this line. |
| `[pineforge] backtest failed` | Open `report.json`. In place of a report it holds one line with the reason. |

## Lesson 2: read the report {#lesson_report}

This prints the result in one line:

```bash
grep -o '"summary":{[^}]*}' report.json
```

| Name | What it says |
| --- | --- |
| `total_trades` | how many trades were closed |
| `wins`, `losses`, `win_rate_pct` | how many of them won, how many lost, and the winners in percent |
| `net_pnl` | what they earned together after fees, in the currency of the account |
| `avg_trade`, `best_trade`, `worst_trade` | the average, the best and the worst of them |
| `max_drawdown` | the deepest fall of these earnings below an earlier peak: zero or a number below it |
| `bars_processed` | how many bars of your file the run has read |

The file also holds every trade, all statistics and the account after each bar. These are
easier to read as a page. Fetch this one file, open it with a double click and choose your
`report.json`:

```bash
curl -fsSLO https://raw.githubusercontent.com/pineforge-4pass/pineforge-release/main/viewer/report.html
```

The page works without the internet, and your report stays on your computer. From top to
bottom it shows:

- the bars that were read, from when to when, and what was set for the run;
- the main figures, from the net profit to the Sharpe ratio;
- **Account**: the value of the account after each bar, and below it the drawdown, which is the
  distance from the highest point so far. Drag over a stretch to enlarge it.
- **Trades**: each trade with its times, its prices and its profit. Click on one, and the curve
  shows where it was.
- **All, long and short side by side**: the statistics in full.

Three things help you to read it right:

- Times are in UTC.
- A position that is still open at the last bar stands in the list of trades, with the last
  price as its exit. It doesn't count among the closed trades.
- The drawdown on the page counts open profit, too. The one in the line above counts closed
  trades only, so the page can show a deeper one.

[Trading metrics](@ref metrics) explains each statistic, and [Report schema](@ref report_schema)
each part of the file. The same script on the same bars always gives the same trades.

## Lesson 3: a strategy of your own {#lesson_own_strategy}

A strategy is a text in Pine Script, version 6. Save this one as `strategy.pine`, in place of
the first:

```pine
//@version=6
strategy("Two averages", overlay = true, initial_capital = 10000,
     default_qty_type = strategy.percent_of_equity, default_qty_value = 10)

fastLength = input.int(10, "Fast length", minval = 1)
slowLength = input.int(30, "Slow length", minval = 2)
stopPercent = input.float(1.0, "Stop in percent", minval = 0.1)
targetPercent = input.float(2.0, "Target in percent", minval = 0.1)

fast = ta.sma(close, fastLength)
slow = ta.sma(close, slowLength)

if ta.crossover(fast, slow)
    strategy.entry("Long", strategy.long)

if strategy.position_size > 0
    stopPrice = strategy.position_avg_price * (1 - stopPercent / 100)
    targetPrice = strategy.position_avg_price * (1 + targetPercent / 100)
    strategy.exit("Exit", "Long", stop = stopPrice, limit = targetPrice)
```

It buys with a tenth of the account when the fast average crosses above the slow one. It sells
when the price has fallen by 1% or risen by 2% since then. Change it as you like, or use a script
that you already have: copy it out of TradingView's Pine Editor and save it under the same name.
It has to have the line `//@version=6`. The editor converts an older script for you.

First ask whether the script is accepted. This needs no prices:

```bash
docker run --rm -e PINEFORGE_TRANSPILE_ONLY=1 \
  -v "$PWD/strategy.pine:/in/strategy.pine:ro" \
  ghcr.io/pineforge-4pass/pineforge-release > strategy.cpp
```

No message means yes. `strategy.cpp` now holds your strategy in C++, and that is what a run
compiles.

If something isn't supported, a message names the line and the column. This one comes from a
script that is an indicator, not a strategy:

```text
[pineforge] transpile error: strategy.pine:2:1: indicator() declarations are not supported; PineForge runs strategies only.
```

The lines below the message say what you can do.
[Why a script is refused](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/main/docs/refusals.md)
explains every such message.

Then run the strategy on your bars, and read the report as in lesson 2:

```bash
bash backtest.sh > report.json
```

## Lesson 4: change the inputs {#lesson_inputs}

You don't have to edit the script to try other values. Name an input by its title, the text in
quotes in its line:

```bash
bash backtest.sh -e PINEFORGE_INPUTS='{"Fast length": "5", "Slow length": "20"}' > report.json
```

The settings in the script's `strategy()` call can be changed in the same way. This run starts with
more money and pays a fee of 0.04% on each order. [Configuration](@ref configuration) names the others.

```bash
bash backtest.sh \
  -e PINEFORGE_OVERRIDES='{"initial_capital": "50000", "commission_type": "percent", "commission_value": "0.04"}' \
  > report.json
```

What you don't name keeps its value from the script. The report page shows what you have set, under
"Set for this run". A title that the script doesn't have stops the run, and `report.json` then says
`unknown input key`.

To compare some values, let the terminal try them one after the other:

```bash
for fast in 5 10 20; do
  bash backtest.sh -e PINEFORGE_INPUTS="{\"Fast length\": \"$fast\"}" > "report-$fast.json"
done
grep -o '"net_pnl":[^,]*' report-5.json report-10.json report-20.json
```

Each round converts and compiles the script again. For many values, use the optimiser that
[is in the image](https://github.com/pineforge-4pass/pineforge-release#find-better-inputs-ask-a-question),
or compile once and [sweep in Python](@ref examples_python_sweep).

## Lesson 5: a run on finer bars {#lesson_finer_bars}

A bar has four prices, and they don't tell which came first, the high or the low. If one bar reaches
both the stop and the target of lesson 3, the run has to assume a way: from the open to the nearer
end of the bar, then to the other end, then to the close. Finer bars show more of the real way.

First make a longer chart out of the bars that you have. If yours are bars of 1, 5 or 15 minutes,
this gives a chart of one hour:

```bash
bash backtest.sh -e PINEFORGE_SCRIPT_TF=60 > report-60.json
```

`60` is an hour, `240` is four hours and `D` is a day. The strategy now calculates once an hour. Its
orders still fill along the four prices of each hourly bar.

Now switch on the bar magnifier. The orders then fill along the finer bars of your file:

```bash
bash backtest.sh -e PINEFORGE_SCRIPT_TF=60 -e PINEFORGE_BAR_MAGNIFIER=true > report-60-fine.json
grep -o '"net_pnl":[^,]*' report-60.json report-60-fine.json
```

If both lines show the same number, the finer bars changed nothing here. If they differ, the second
one is closer to what the market did.

With bars of one minute, a run can build the smaller bars that TradingView uses for any chart of 10
minutes or longer. [Bar magnifier](@ref magnifier) has the table. A script can also switch the
magnifier on itself, with `use_bar_magnifier = true` in its `strategy()` call.

## Lesson 6: live with the same script {#lesson_live}

In a backtest all bars are there from the start. In a live run the strategy first reads its history,
and then gets each new bar when that bar is over. The program `pineforge-live` does this. It works
out the orders and writes them down. It sends them to nobody unless you name an address.

The program takes a strategy as a compiled library. The image can make it and leave it in a folder
of yours. That folder has to be empty:

```bash
mkdir library
bash backtest.sh --user "$(id -u):$(id -g)" -v "$PWD/library:/library" \
  -e PINEFORGE_BUILD_ONLY=1 -e PINEFORGE_WORK_DIR=/library
```

This compiles your strategy and runs nothing. The library is `library/strategy.so`, and with
`--user` it belongs to you.

The program itself isn't in the image. The release has it ready for Linux. Fetch the one of the same
version:

```bash
version=$(docker inspect --format '{{ index .Config.Labels "io.pineforge.engine.version" }}' \
  ghcr.io/pineforge-4pass/pineforge-release:latest)
release="https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$version"
archive="pineforge-live-v$version-linux-$(uname -m).tar.gz"
curl -fLO "$release/$archive"
curl -fLO "$release/$archive.sha256"
sha256sum -c "$archive.sha256"
mkdir pineforge-live
tar -xzf "$archive" -C pineforge-live --strip-components=1
```

Your library can need a system as new as the image, which is Debian 13. So let the program run
inside the image, too. Then your own Linux may be older. Save this command as `live.sh`:

```bash
docker run --rm -i --user "$(id -u):$(id -g)" \
  -v "$PWD:/lessons" -w /lessons \
  --entrypoint /lessons/pineforge-live/bin/pineforge-live \
  ghcr.io/pineforge-4pass/pineforge-release "$@"
```

To see it work without waiting for the market, cut your file in two. Its last 200 bars play the new
ones. The file has to be in the first form of lesson 1, with `timestamp`:

```bash
head -n -200 ohlcv.csv > history.csv
tail -n 200 ohlcv.csv | awk -F, '{
  printf "{\"type\":\"bar\",\"bar\":{\"ts_open\":%s,\"o\":%s,\"h\":%s,\"l\":%s,\"c\":%s,\"v\":%s}}\n",
    $1, $2, $3, $4, $5, ($6 == "" ? "null" : $6)
}' > bars.jsonl
```

Start the run. In place of `15`, write the timeframe of your own bars:

```bash
bash live.sh run \
  --strategy library/strategy.so \
  --warmup history.csv --script-tf 15 --mode bars \
  --feed bars.jsonl --ledger live.sqlite3 \
  --symbol EXCHANGE:SYMBOL --session 24x7 --timezone UTC \
  --syminfo type=crypto --syminfo currency=USD --syminfo pointvalue=1 \
  --syminfo mintick=0.01 --syminfo mincontract=0.00001
```

These are the facts of `market.json`: put in the ones from yours. An input is set with
`--input "Fast length=5"`. The file after `--ledger` belongs to this one run. With another input,
another script or other bars, name a new file there.

At the end the program prints a line that contains `"inputs_committed":200`. All that it did is in
the ledger, the file `live.sqlite3`:

```bash
bash live.sh actions --ledger live.sqlite3 --after 0
bash live.sh report --ledger live.sqlite3
```

The first command prints one line for each order that filled on the new bars. The second prints the
trades, the profit and the equity so far.

For real prices, another program hands over each bar as it closes. You have it already, as
`pineforge-live/bin/pineforge-feed`. The guide of the live program shows this
[with play money](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#live-prices-with-play-money).
For `build-feed/pineforge-feed` in its commands write the path above, and for
`build-live/bin/pineforge-live` write `bash live.sh`. The guide also tells how orders reach a server
of your own, and how a run goes on after a stop.
[Backtest vs live](@ref backtest_vs_live) says where the two can differ.

If a release has no ready program for your system, build it from source, and your library with it. For
that, put your C++ from lesson 3 in the place of the tutorial's strategy:

```bash
git clone --branch "v$version" https://github.com/pineforge-4pass/pineforge-engine.git
cp strategy.cpp pineforge-engine/tutorial/macd/generated.cpp
```

Then do in that folder what [the guide](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#build)
says. One build makes the program, `build-live/bin/pineforge-live`, and your library,
`tutorial/macd/strategy.so`. Use these two in place of `bash live.sh` and `library/strategy.so`.

## Where to go from here

| If you want to … | Read |
| --- | --- |
| know why an order filled at its price | [Order execution model](@ref fill_model) |
| use other timeframes inside a script | [Multi-timeframe](@ref mtf) |
| use the prices of other symbols inside a script | [Other symbols' bars](https://github.com/pineforge-4pass/pineforge-release#other-symbols-bars-pineforge_symbol_feeds) |
| convert scripts from Python | [The converter's quick start](https://github.com/pineforge-4pass/pineforge-codegen-oss#quick-start) |
| run a strategy from a program of your own | [FFI from Python](@ref ffi_python), [Pure C](@ref examples_c), [Rust](@ref examples_rust) |
| write a strategy in C++ or C, without Pine | [Native engine](@ref native_engine) |
| know how much memory a run needs | [Memory management](@ref memory_management) |
