# Lessons: from the first run to a strategy of your own {#lessons}

@tableofcontents

In seven short lessons you run a backtest on your own bars, read its report, write a
strategy, change its inputs, run it on finer bars, run it live on new bars, and then feed
it from a program of your own.

The first five lessons need only [Docker](https://docs.docker.com/get-docker/). Their
commands are for a terminal on Linux or a Mac. For Windows, the page of our image shows
[how to write such commands in PowerShell](https://github.com/pineforge-4pass/pineforge-release#on-windows-and-on-a-mac).
A Mac without Docker has [a page of its own](@ref mac_without_docker). The last two need
Linux.

## Lesson 1: a first run on your own bars {#lesson_first_run}

Make a folder and stay in it for all lessons. Fetch a strategy into it. This one is the
strategy that the [MACD tutorial](@ref tutorial_macd) explains:

```bash
mkdir -p lessons && cd lessons
[ -e strategy.pine ] || curl -fsSL -o strategy.pine https://raw.githubusercontent.com/pineforge-4pass/pineforge-engine/main/tutorial/macd/strategy.pine
```

A file of that name that is there already stays as it is.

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

If you have no prices at hand, this fetches a made-up week of them, unless there is an
`ohlcv.csv` already:

```bash
[ -e ohlcv.csv ] || curl -fsSL -o ohlcv.csv https://raw.githubusercontent.com/pineforge-4pass/pineforge-engine/main/tutorial/data/made_up_15m_7d.csv
```

Then say which market the bars come from, in a file with the name `market.json`. This one
fits a coin that trades around the clock:

```json
{"type": "crypto", "currency": "USD", "mintick": 0.01, "pointvalue": 1, "mincontract": 0.00001, "session": "24x7", "timezone": "UTC"}
```

`currency` is what the prices are in. `mintick` is the smallest step of the price, and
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
- The drawdown on the page counts open losses, too. The one in the line above counts closed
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
`unknown input key`. If two inputs share a title, the title names the first one alone, and nothing
says so: write `Length#2` for the second and `Length#3` for the third.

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
out the orders and writes them down. It sends them to nobody unless you name an address. Before you
name one, go through the six steps at the top of
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810).

**We have tested live runs with made-up and recorded prices, and never with an order at a real
broker.**

**This lesson hands in closed bars (`--mode bars`), which is right for trying it out and wrong for
real orders: with `pineforge-live` 2.0.0 and 2.0.2 every market order leaves one chart bar late,** on
an hourly chart an hour, on a daily chart a day. For real orders feed single trades (`--mode ticks`); a script with
`request.security` or `varip` is refused there. Or let the strategy trade on the close, with
`--override process_orders_on_close=true`, and test it with the same setting: then a market order
leaves in time, but a stop, a limit or a target still waits for the end of its chart bar.

**A script that has `request.security` or `varip` AND a stop, a limit or a target can't trade in time
with `pineforge-live` 2.0.0 or 2.0.2 in either way: don't let it send real orders.**

**Give your inputs and settings to this program as options, such as `--input "Fast length=5"`, or
`--override default_qty_type=fixed --override default_qty_value=1` for orders of one contract.** It
doesn't read `PINEFORGE_INPUTS` and `PINEFORGE_OVERRIDES` from lesson 4, and it doesn't say so yet:
it then trades with the script's own values and sizes. Before you name an address, look at the size
in the first order, under `contracts`. The command for that stands further down.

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

**Do you mean to send your orders to an address? Then put [the repaired program for 2.0.2](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/live-2.0.2-repaired)
in place of this one**, by the lines on its page: its `redeliver` leaves out every order that your program has answered with a yes, and at its end and at each start it names the others and says what to do with them.
With recorded bars, as in this lesson, every order comes out of an old price: the program says how many
there are and sends them thirty seconds later. Until then nothing arrives at your address, and nothing is wrong.

Your library can need a system as new as the image, which is Debian 13. So let the program run
inside the image, too. Then your own Linux may be older. Save this command as `live.sh`:

```bash
docker run --rm -i --user "$(id -u):$(id -g)" \
  -v "$PWD:/lessons" -w /lessons \
  --entrypoint /lessons/pineforge-live/bin/pineforge-live \
  ghcr.io/pineforge-4pass/pineforge-release "$@"
```

To see it work without waiting for the market, cut your file in two. Its last 500 bars play the new
ones. The file has to be in the first form of lesson 1, with `timestamp`:

```bash
head -n -500 ohlcv.csv > history.csv
tail -n 500 ohlcv.csv | awk -F, '{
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
another script or other bars, name a new file there. **With an address for your orders a new file
alone sends every order since the end of `history.csv` once more: begin anew by steps 3 and 5 of
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) then.**

At the end the program prints a line that contains `"inputs_committed":500`. All that it did is in
the ledger, the file `live.sqlite3`. This prints one line for each order that filled on the new
bars, and nothing if none did:

```bash
bash live.sh actions --ledger live.sqlite3 --after 0
```

The report so far is one long line. Save it, and look at the equity and the open profit first. Its
`closed_trades` are the trades:

```bash
bash live.sh report --ledger live.sqlite3 > live-report.json
grep -o '"equity":[^,]*,"input_cursor":[^,]*,"open_profit":[^,]*' live-report.json
```

For real prices, another program hands over each bar as it closes. You have it already, as
`pineforge-live/bin/pineforge-feed` (for OKX take
[the repaired feed](https://github.com/pineforge-4pass/pineforge-data/releases/tag/feed-for-live-2.0.2),
the one that comes with 2.0.2 gets no prices there). The guide of the live program shows this
[with play money](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#live-prices-with-play-money).
For `build-feed/pineforge-feed` in its commands write the path above, and for
`build-live/bin/pineforge-live` write `bash live.sh`. The guide also tells how orders reach a server
of your own, and how a run goes on after a stop.
[Backtest vs live](@ref backtest_vs_live) says where the two can differ.

**Is that server on the same computer? Then write `--network host -e MY_WEBHOOK_SECRET` behind
`docker run --rm -i` in `live.sh`.** Inside the container `127.0.0.1` is the container itself, and
without the first word no order arrives. The second one hands in the word that signs the orders;
if yours has another name, write that one. With Docker Desktop, host networking has to be switched on
in its settings first, as [Docker's own page](https://docs.docker.com/engine/network/drivers/host/) says.
Ask through your own `live.sh`, while your server is running, with its port in place of 8787. It has
to say `reached`:

```bash
bash <(sed 's|--entrypoint [^ ]*|--entrypoint bash|' live.sh) \
  -c 'echo > /dev/tcp/127.0.0.1/8787' && echo reached
```

If you close the window of a run, it goes on in its container until the last try is through.
With `--feed-url` it goes on trading until you stop it.
`docker ps` shows it, and `docker stop` with its name ends it.

If a release has no ready program for your system, build it from source, and your library with it. For
that, put your C++ from lesson 3 in the place of the tutorial's strategy:

```bash
git clone --branch "v$version" https://github.com/pineforge-4pass/pineforge-engine.git
cp strategy.cpp pineforge-engine/tutorial/macd/generated.cpp
```

Then do in that folder what [the guide](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#build)
says. One build makes the program, `build-live/bin/pineforge-live`, and your library,
`tutorial/macd/strategy.so`. Use these two in place of `bash live.sh` and `library/strategy.so`.

## Lesson 7: a stream of your own {#lesson_own_stream}

In lesson 6 the new bars came out of a file. Here they come from a program of yours, trade by
trade, while the run goes on. That is also the way for real orders, for from trades a market order
leaves in time; we have never tried it with an order at a real broker. Where the program gets its
trades is up to you: an exchange, your broker, a database. As in lesson 6, the run sends its orders
to nobody unless you name an address, and before that come
[the six steps](https://github.com/pineforge-4pass/pineforge-engine/issues/1810).

Between the two stands a file, `trades.csv`. Your program, the source, adds one line to it for
each trade. The run reads it from the top and waits for more. So you can stop the run and start it
again, and it misses no trade. **With an address for your orders ask before each new start which of
them haven't arrived, for an order that was tried in vain isn't sent again by itself.** How you ask,
and what to do then, says the paragraph that begins with *Never leave out `--failed-only`*, at the
top of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810).
Whether to go on at all, and how, says its step 6.

You need Python 3 and the folder of lesson 6: `history.csv` is the past that the strategy reads
first, `library/strategy.so` the strategy, and `live.sh` the command. This source makes up ten
hours of trades and writes them within a minute, so that you can try it at once. Save it as
`my_source.py`:

```python
import math
import sys
import time

MINUTES = 15  # the length of the bars in history.csv

last = open("history.csv").read().split()[-1].split(",")
if not (last[0].isdigit() and len(last[0]) in (12, 13)):
    sys.exit("The times in history.csv have to be in milliseconds, as in lesson 6.")
begin, price = int(last[0]) + MINUTES * 60_000, float(last[4])
with open("trades.csv", "x") as file:  # "x" never writes over a file that is there
    print(begin, "start", "", sep=",", file=file, flush=True)
    for n in range(40 * MINUTES):
        trade = round(price * (1 + math.sin(n / 50) / 25), 2)
        print(begin + n * 60_000, trade, 0.1, sep=",", file=file, flush=True)
        time.sleep(0.1)
```

A second program hands the trades on to the run. It stays the same when you write a source of your
own. Save it as `my_stream.py`. (Is an older one there, with a run of yours? Stop the run, save this
one over it, and start the run again: it goes on with the same files.)

```python
import json
import math
import os
import signal
import sys
import time

MINUTES = 15  # the length of the bars in history.csv

for name in (signal.SIGINT, signal.SIGPIPE):
    signal.signal(name, signal.SIG_DFL)  # end without a traceback when the run ends
if not os.path.exists("trades.csv"):
    sys.exit("There is no trades.csv yet. Start your source first.")
had = int(sys.argv[1])  # so many lines the run has had already
last = open("history.csv").read().split()[-1].split(",")
if not (last[0].isdigit() and len(last[0]) in (12, 13)):
    sys.exit("The times in history.csv have to be in milliseconds, as in lesson 6.")
begin = int(last[0]) + MINUTES * 60_000


def lines():
    """The lines of trades.csv from the top, then each new one as it comes."""
    line = top = b""
    with open("trades.csv", "rb") as file:
        while True:
            line += file.readline()
            if line.endswith(b"\n"):
                top = top or line
                yield line.decode().strip()
                line = b""
                continue
            time.sleep(0.1)
            with open("trades.csv", "rb") as now:  # read on only if it is still the same file
                same = os.path.sameopenfile(now.fileno(), file.fileno())
                same = same and now.readline().startswith(top)
            if not same or os.stat("trades.csv").st_size < file.tell():
                sys.exit("trades.csv was written anew while the run was reading it.")


before = handed = number = 0
started = now = time.monotonic()
anew = "stop the run, look at your account, mend the source, and begin anew with step 1 of lesson 7."
close = None  # the price of the last trade in the last bar of history.csv
ahead = begin / 1000 - time.monotonic()  # the last line's time, against a clock that nobody sets
aside, since, least = [], 0, 0  # lines from the future wait here for the next ones, a minute long
left_out = open("left-out.csv", "a+")  # number and text of those with a wrong time: out at each start
left_out.seek(0)
wrong = set(left_out.read().splitlines())
for place, line in enumerate(lines(), 1):
    here, name = f"Line {place} of trades.csv, {line!r}: ", f"{place},{line}"
    try:
        when, price, quantity = line.split(",")
        when, begins = int(float(when)), price == "start"
        price = float(price) if price and not begins else None
        quantity = float(quantity) if quantity else None
        if not math.isfinite((price or 0) + (quantity or 0)):
            raise ValueError("nan and inf are no numbers")
    except ValueError:
        sys.exit(here + "a line has to look like 1777486500000,1000.25,0.5")
    if not 10**11 < when < 10**14:
        sys.exit(here + "the time has to be in milliseconds.")
    if begins:
        if max(when, before) > begin:
            sys.exit(here + "the source began to listen too late, so trades before this are missing, or it "
                     "writes local time in place of UTC.")
        close = None
        continue
    if place == 1:
        sys.exit(here + "the first line has to say when the source began: 1777486500000,start,")
    if name in wrong:
        print(here + "left out, because its time is wrong.", file=sys.stderr)
        continue
    if when < before:
        print(here + "left out, because it is older than the line before it.", file=sys.stderr)
        continue
    now, last_now = time.monotonic(), now
    lead, clock = when / 1000 - now, time.time() - now  # the line's time, and this computer's
    far = handed >= had and lead > max(ahead, clock) + 60  # a minute further than the last line taken
    if far and not aside:
        print(here + "its time is ahead of this computer's clock. The next lines show which of the two is "
              "wrong; until then all lines like it wait.", file=sys.stderr)
    if far:  # their minute begins, and it begins anew if they run faster than time
        since, least = (now, lead) if not aside or lead > least + 60 else (since, min(least, lead))
    if (far and now < since + 60) or (aside and price is None and not far):  # a time alone decides nothing
        aside.append((when, price, quantity, here, name, lead))
        continue
    if far:
        print("For a minute every line was ahead of this computer's clock, so they count now. Is the clock "
              "wrong? Set it. Is it right? Then your source writes wrong times: " + anew, file=sys.stderr)
    taken = []
    for one in [*aside, (when, price, quantity, here, name, lead)]:
        if one[5] <= lead + 60:  # it was no further ahead than this last one, so its time is right
            taken.append(one)
            if one[5] > ahead - 60:  # one that lags by more was held up on its way: no measure
                ahead = one[5]
            continue
        print(one[3] + "left out, because its time is wrong.", file=sys.stderr)
        print(one[4], file=left_out, flush=True)
    aside = []
    for when, price, quantity, here, *_ in taken:
        if when < before:
            print(here + "left out, because it is older than the line before it.", file=sys.stderr)
            continue
        before = when
        if when < begin:
            close = price or close
            if clock - lead > 1500 and now > max(started + 60, last_now + 0.1):  # written just now, yet old
                print(f"{here}it is older than the end of history.csv, as every line so far, so the run "
                      f"hears nothing. It is {(clock - lead) / 3600:.1f} hours behind this computer's clock: "
                      "does your source write local time in place of UTC? Then " + anew, file=sys.stderr)
                started = math.inf  # said once
            continue
        if close not in (None, float(last[4])):
            sys.exit(f"The last bar in history.csv ends at {last[4]}, but the last trade in it was at {close}. "
                     "Was the bar still running when you saved it?")
        event = {"type": "time", "ts": when}
        if price is not None:
            if price <= 0:
                continue
            number += 1
            event = {"type": "tick", "ts": when, "seq": number, "price": price}
        if quantity is not None:
            event["qty"] = quantity
        handed += 1
        if handed > had:
            print(json.dumps(event), flush=True)
```

This command starts the run. Everything is as in lesson 6 but for `--mode ticks`, the feed and the
name of the ledger. With single trades the run refuses a script that has `request.security`, `varip`
or `process_orders_on_close=true`, and names it at the start. Inputs and settings go in as options,
as in lesson 6. `--feed -` means that the lines come through the pipe. The first lines ask the
ledger how far the run has come, so that the next start goes on from there. The long line with which
a run ends goes to `last-run.json`, so that it doesn't hide what `my_stream.py` says. If your bars
aren't 15 minutes long, change `MINUTES` in both programs and `--script-tf` here. Save it as
`stream.sh`:

```bash
had=0
if [ -e stream.sqlite3 ]; then
  had=$(bash live.sh report --ledger stream.sqlite3 | grep -o '"input_cursor":[0-9]*' | cut -d: -f2)
fi
python3 my_stream.py "$had" | bash live.sh run --from-input "$had" \
  --strategy library/strategy.so \
  --warmup history.csv --script-tf 15 --mode ticks \
  --feed - --ledger stream.sqlite3 \
  --symbol EXCHANGE:SYMBOL --session 24x7 --timezone UTC \
  --syminfo type=crypto --syminfo currency=USD --syminfo pointvalue=1 \
  --syminfo mintick=0.01 --syminfo mincontract=0.00001 > last-run.json
```

Start the source in one terminal:

```bash
python3 my_source.py
```

Start the run in a second one, in the same folder:

```bash
bash stream.sh
```

In a third one this prints each order as it fills. End it with Ctrl-C: if you only close the window,
it runs on.

```bash
bash live.sh actions --ledger stream.sqlite3 --after 0 --follow
```

**Does a program of your own deal these orders? Then start this line again behind the last number
that it has had, `--after N`: with `--after 0` it gets every order of the run once more.** (Only
behind a new ledger, as from step 4 below on, it begins with `--after 0`.)

Ctrl-C ends the run as well. Try it while the source is still writing, then start the run again with
the same command. It takes the trades that came in the meantime and goes on. After a crash it does
the same. (With an address for your orders do first what the beginning of this lesson says.) Leave
`history.csv`, `trades.csv`, `left-out.csv` and the ledger in place for that.

**With an address for your orders look before each start whether you are in the right folder and
`stream.sqlite3` still lies there.** If it doesn't, `stream.sh` begins a new ledger, with the program
of 2.0.2 without a word, and every order since the end of `history.csv` leaves once more; an old copy
of it sends again whatever the right one has sent since. **Has that happened, or is the ledger gone?
Then begin anew at step 1 below: going back to the old ledger sends orders twice as well.**

Now write a source of your own, in any language. For each trade it adds a line to the end of
`trades.csv`: the time in milliseconds since 1970 (UTC), the price, the quantity, without a minus
also for a sale.

```text
1777486500000,1000.25,0.5
```

The run reads `history.csv` only when it starts. So go in this order, and no trade is missing
between the two files:

1. Stop the run and your source, if they are going, and whatever reads the orders with `--follow`:
   it stays in the old file, even in a deleted one, and no order of the new run reaches it. (Start it
   again behind step 4, with `--after 0`.) Then delete what the trial has left: `trades.csv`,
   `left-out.csv` and each file whose name begins with `stream.sqlite3`. If the run has sent real
   orders, move these files to another folder instead: the ledger is the list of what the run has
   ordered, not of what has arrived.
2. Start your source. Its first line repeats the time of the first trade that it gets, with the
   word `start` in place of the price: `1777486500000,start,`. Then comes that trade itself. So
   only the exchange's clock counts, not the one of your computer. On a market that closes start it
   in the day's last bar if you can: then the new run is there before the next opening.
3. Wait until the bar in which that trade lies is over. Then save your bars up to and including
   it as `history.csv`, in the form of lesson 6, with times in milliseconds. Leave out the bar that
   is still running: many exchanges give it as the last row.
4. Start the run. If your source began too late, `my_stream.py` says so and stops. If it writes local
   time in place of UTC and is hours behind by that, the run hears nothing, and `my_stream.py` says so
   behind a minute. **With an address
   for your orders do this step by steps 3 and 5 of
   [the six steps](https://github.com/pineforge-4pass/pineforge-engine/issues/1810), first without
   the address:** the new run can hold something else than your account. A program that reads the
   orders with `actions` and deals them counts as an address: let it read only the ledger that step 5
   begins. (The ledger's name stands in `stream.sh` three times.) From step 1 until then no order
   leaves, no stop either: if your account holds something in that time, watch it yourself.

These rules keep the run right:

- If your source was stopped, or has lost some trades, let it first write every trade that isn't in
  the file yet, and only then newer ones. If your exchange numbers its trades, go by the number:
  several trades can have the same time, and none may stand there twice. If your source can't get
  them, begin again at step 1.
- **If your source is ended in the middle of a line, or the power goes, the end of `trades.csv` can be
  half a line or a row of empty bytes. So let your source take away everything behind the last whole
  line at each start, and wait a second before it writes on:** else the next trade is glued to it, and
  the run ends at this line, at every start, with your position open. `my_stream.py` says
  `a line has to look like ...` then, or `the time has to be in milliseconds`. (A run that is reading
  while the file gets shorter says that it `was written anew` and ends: start it again, as after any
  stop.) **When the power goes, the last whole lines can be gone as well, although the run has had them:
  its ledger is on the disk at once, your file some seconds later. Let your source write the same lines
  once more:** at each start the run passes over as many lines as it has had, so without them it passes
  over new ones, and no screen says a word. **Has your run ended at a broken line?** Stop the source and
  take the half, or the empty bytes, out of that line, so that only the whole trade behind it is left (a
  time has thirteen digits). This takes out empty bytes:
  ``tr -d '\000' < trades.csv > mended.csv && mv mended.csv trades.csv``.
  Then look at the times: if trades are missing in front of that line, as the one that the half belonged
  to, or those of the seconds before the power went, put them back there, each in a line of its own. If
  you can't get them, look at your account and begin anew with step 1 above. Else start both again, as
  after any stop: the source first writes what was traded while you mended the file, as the rule above
  says.
- A source that goes on without the missing trades has to write a new `start` line first, again
  with the time of the trade that follows. `my_stream.py` stops there, and the run doesn't trade
  on a hole.
- If the last bar in `history.csv` ends at another price than the last trade in it, `my_stream.py`
  stops. Was the bar still running when you saved it? Then delete each file whose name begins with
  `stream.sqlite3`, save the bars again, and start again. (If the run has sent real orders, keep these
  files and do steps 3 and 5 of the list on live runs instead.) If it was over, your bars aren't made
  of the same trades, as at some exchanges: then take out the three lines from `if close not in` on.
- If your source dies, the run only waits, as in a quiet market, also while it holds a position. So
  let your source tell you when it stops.
- Never make up a trade: the run would trade on it.
- Only add to the end of `trades.csv`, and don't open it in an editor while the source is writing.
- The lines stand in the order of their times. If one comes too late, `my_stream.py` names it and
  leaves it out.
- **A line whose time is more than a minute ahead of this computer's clock waits,** and so does each
  further one like it: either its time is wrong, or the clock is. As soon as a trade comes with a
  right time, theirs were wrong, and they are left out: else every right line behind them would come
  too late, and the run would hear nothing more. If you set the clock, the next trade hands them on.
  If every line is as far ahead for a minute, they are handed on as well, and the screen asks you to
  look at the clock. **Is it right? Then your source writes wrong times, and to mend it isn't enough,
  for each right line is older than those: stop the run, look at your account, mend the source, and
  begin anew with step 1 above.** A stop that one of the waiting lines touches leaves only when they
  are handed on, so keep the clock in time. A line with the time alone waits behind them, too, until
  the next trade: if the day's last trade has a wrong time, an exit at the close comes only with the
  next morning's first one. `left-out.csv` keeps the lines with a wrong time, for each later start has
  to leave them out again.
- **After an outage let your source write what it has missed in one go, and in UTC.** A wrong time
  creeps in there most easily, if the trades that it fetches are in local time: look at the first
  lines of that part. If `my_stream.py` leaves them out, the run has never heard of these trades: stop
  it, look at your account, mend that part, and begin anew with step 1 above.
- **Does the screen say for longer than a minute, of every new line, that it is older than the line
  before it? Then the run hears nothing more:** wrong times have gone through, as those of a source
  that runs ahead for a while, or of an outage that comes in pieces, more than a minute apart. Stop
  the run, look at your account, mend the source, and begin anew with step 1 above. Do the same if a
  start names the trades of more than a minute in a row as older: a line in front of them has a wrong
  time, whose hour has passed while the run was stopped, and the run has never heard of them.
- A line up to a minute ahead goes through, and the right ones behind it come too late until the clock
  has reached its time: a stop that the price touches only in between doesn't leave.
- Write real trades alone. `my_stream.py` leaves out a price of 0, which some sources send while
  trading is halted. If your market can really trade at 0 or below, as a spread can, take out the
  two lines behind `if price is not None:`.
- A bar is over when the first trade behind it comes. If your market is quiet and you don't want to
  wait for that, write a line with the time alone, `1777486500000,,`, once your source has nothing
  older to give. Don't write it by the clock on your wall alone: a trade can still be on its way.
  **On a market that closes, as shares and futures do, write that line at every close,** before the
  first trade that is stamped at the close or later: else a position that your script closes at the
  end of the day (`immediately = true`) can stay open until the next morning. On a day that closes
  early it is that day's close, and the run has to know the day's hours before it comes
  (`--syminfo session_corrections=20261224=0930-1300`): else `session.islastbar` is true on no bar of
  that day. **Leave out the trades from outside the hours that you have named:** the run makes chart
  bars of them and sends orders on them. If your run has had such trades already, leaving them out from
  now on isn't enough: look at your account first, for a position whose exit never came is still open
  there, and begin anew with step 1 above, for `trades.csv` still holds those trades and would hand
  them in once more. For real orders ask your broker first what becomes of an order that comes behind
  the close: if it refuses it, leave out the line at the close; such an exit then comes with the next
  morning's first trade, on a chart of 5, 15 or 30 minutes as well.
- If you don't have the quantity, leave its place empty: `1777486500000,1000.25,`. The bars then
  have no volume.

If your source gives finished bars instead of trades, send the lines of lesson 6 through the pipe,
with `--mode bars --feed -`, and each bar only when it is over. From finished bars the run is right,
but an order at market leaves one whole bar late. For real orders feed it trades, or read at the
beginning of [lesson 6](@ref lesson_live) what else is in time.
[Feed format](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#feed-format)
has every field.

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
