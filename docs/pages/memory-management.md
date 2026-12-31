# Memory management {#memory_management}

@tableofcontents

This page tells how much memory a run can use, which part of it is
bounded, and which part grows with the bars, the trades or the open orders of
the strategy it runs.

* **You run a backtest, or you build an app on it.** Start with [the short
  answers](#memory_short). The sections after them have the details: [the memory of
  a run before it starts](#memory_plan), [what happens at a limit](#memory_limits),
  [a limit for the whole program](#memory_process), [the size of a
  container](#memory_container) and [a limit for the stores](#memory_total).
* **You have a Mac or Windows.** Read [what you get there](#memory_mac_windows).
* **You run a strategy live.** Read [the memory of a live run](#memory_live).
* **You write your own host.** The sections after them name every store and its
  size. [One table](#memory_scaling) says what each store grows with.

Figures are engine constants, documented admission
policy values, or formulas evaluated by hand from the sources named. None is
an RSS measurement unless the text says it was measured.

## The short answers {#memory_short}

**How much does a run take?** Add `--memory-plan` to its command. The program then
runs nothing and prints one line of numbers. `total_bytes` is the memory: the program
itself, all bars, the waiting orders and open lots, the lists of the script, and room for
the engine's rows. It grows with the bars, by 48 bytes for a bar of the chart and 56 for a
bar of another symbol. `files_bytes` is the room for the files: the bar files, the work
files and the report. It has room for one closed trade on every bar of the chart, or for
[the number that you say](#memory_closed_trades). [What one order, one lot and one exit
cost](#memory_record_sizes) stands in a table.

**What happens when the room is full?** With a disk the run goes on. Closed trades,
history, waiting orders, open lots and other rows move into work files, and the engine
reads them back when it needs them. What the script keeps for itself, its lists and long
texts, [goes to files too](#memory_heap) when a limit leaves no more room for it. So a
backtest or a live run with a limit ends with the same result as one without, whatever the
limit is. It only takes longer: not at all while there is room, and many times as long for a
script that jumps about in lists of several times its limit. Without a disk the work files
are memory too, so set [one limit for the program and
its files](#memory_container). [One option](#memory_no_disk) keeps them in memory on every
machine. [One table](#memory_limits) has every limit.

**What works on a Mac and on Windows?** All of it, when you run the image with
Docker. [Two things are different there](#memory_mac_windows).

**How small can the limit be?** As small as `minimum_bytes` of the plan: the program, its
bars and 12 MiB to work in. Most backtests take hardly longer there. But one with
thousands of waiting orders, or with many series that it reads far back, can take
[ten times as long](#memory_process) and more. With the limit that `auto` sets these take
hardly longer either. So take `auto` where there is room for it.

## Know the memory of a run before it starts {#memory_plan}

Add `--memory-plan` to the command of a run. The program then runs nothing. It
prints one line of JSON that says how much memory this run needs.

```bash
pineforge-run --so strategy.so --ohlcv chart.csv --input-tf 1 --script-tf 60 \
    --symbol-feeds index.json --memory-plan
```

Three keys matter most:

* `total_bytes` is the number for the program. Use it as the
  [limit of the run](#memory_process).
* `container_bytes` is the number for a container that keeps its files in memory,
  as Cloud Run does. `container_disk_bytes` is the number for a container that
  has a disk for them. Use the one that fits as the
  [memory of the container](#memory_container).

The number depends on the strategy, on its settings and on how many symbols and
bars it loads. It does not depend on what the run does. Two trades and 100,000
trades give the same number. A target timeframe of one minute and one of a day
give the same number too. The same command prints the same number every time.

`run_json.py` has the same option. It is another program, so it has a number of
its own. Ask the program that will do the run. The plan works on Linux. A
[live run](#memory_live) has a plan too.

### Plan before you have the bars

The plan does not need the bar files. Write how many bars there will be in the
place of each file:

| In place of | Write |
| --- | --- |
| `--ohlcv FILE` or `--ohlcv-bin FILE` | `--chart-bars N` |
| `--aux-security-feed FILE` | `--aux-bars N` |
| a file name in the index of `--symbol-feeds` | the number of bars |

This index stands for 40,000 and 7,000 one-minute bars of two symbols:

```json
{"symbols":{"EXAMPLE:ONE":{"feeds":{"1":40000}},"EXAMPLE:TWO":{"feeds":{"1":7000}}}}
```

The chart's own feeds, `own_feeds` in the index, take a number too.

`total_bytes` is the same as with files of these lengths, to the byte. A chart
that you do not name counts 0 bars. Every feed in the index counts, also one that
the script never asks for.

The plan can't know the size of a file that is not there. It takes each number
for a binary file, with 48 bytes for each bar. A CSV file is larger. This changes
`files_bytes` and `container_bytes` only. [Put the real size
in](#memory_formula_file) if your files are CSV files.

Only a plan takes numbers of bars. A run refuses them. A plan with files counts
their rows, but it does not check them. A bad row shows when the run reads it.

### What the plan prints

The plan is one line on standard output. If the command asks for a report
channel, the plan counts the channel but does not open it. All sizes are in
bytes.

| Key | What it says |
| --- | --- |
| `program_name` | The program that this number is for: `pineforge-run` or `run_json.py` |
| `program` | The program, its libraries and the strategy, with the start and the stack |
| `bars` | The bars of every file, and the copies that the engine keeps |
| `reading` | One fixed size for reading a file, CSV or binary. When the longest line of the CSV files has more than 64 KiB, each byte above that adds 8 |
| `engine` | What the engine needs beside its stores: requests, open positions, waiting orders and the script's own values and lists. `pineforge-run` names the parts in `engine_parts` |
| `arena` | The scratch area of the [jailed profile](#memory_closed), else 0 |
| `outputs` | What it takes to record `--outputs` |
| `report` | What it takes to write the report |
| `spare` | 2 MiB and a fiftieth of the parts above, for the allocator, and what it takes to begin with whole MiB |
| `stores` | What the [engine's stores](#memory_total) get under the limit. Without a limit: what they would get under `total_bytes` |
| `minimum_bytes` | The smallest limit that this run accepts: `program`, `bars`, `arena`, `outputs` and 12 MiB to work in. `run_json.py` adds `reading` and `report`, which Python keeps itself. Most runs take hardly longer there, [a few much longer](#memory_process) |
| `total_bytes` | The number for the program: all parts from `program` to `spare`, the smallest size of each store, and 64 MiB. With `--memory-limit M`: the same parts, M and 16 MiB |
| `files_bytes` | All files of the run: its bar files, its work files and its report. In the jailed profile: the bar files, and the copy of the report that a report channel keeps |
| `files_bytes_without_trades`, `files_bytes_per_trade` | The files of a run that closes no trade, and what each closed trade adds to them |
| `closed_trades` | How many closed trades have room in the work files and in the report: one for each bar of the chart, or [the number that you say](#memory_closed_trades) |
| `trade_rows_returned` | True when the run gives the rows of its closed trades back while it goes on, so that no room is counted for them. Null when the strategy library is too old for a plan of `pineforge-run` |
| `container_bytes` | The number for a [container](#memory_container) that keeps all these files in its memory. From this size on it has room for the run with up to `closed_trades` closed trades, whatever its orders do. Only what `open` names can need more. The library (`--so`) and the generated source (`--generated-cpp`) are in it too |
| `container_bytes_without_trades`, `container_bytes_per_trade` | The same number for a run that closes no trade, and [what each closed trade adds](#memory_closed_trades) |
| `container_refused_below_bytes` | Below this size of a container without a disk [no run starts](#memory_container_shares). It is no size to order: between it and `container_bytes` a run can end because its files or its orders need more than their share |
| `container_disk_bytes` | The number for a container that has a disk for the files of the run. The library and the generated source are in it too |
| `scratch_area_bytes` | The size that the scratch area should have. It is there only in the jailed profile |
| `container_memory_limit` | The size of the container. It is there only when you set [one limit for a container](#memory_container) |
| `work_file_limit` | The share of the files in that container. Null when they lie on a disk, where they [take nothing of it](#memory_container_disk). It is not there in the jailed profile |
| `report_channel_limit` | The share of that container for the copy of the report that a report channel keeps, or null when the files lie on a disk. It is there only when the command asks for such a channel |
| `process_memory_limit` | The limit of the run. It is there only when you set one, and in a container with a limit it is what the program gets of it |
| `open` | What can still go above the number, in words |
| `formula` | The factors to [work the number out](#memory_formula_file) for other bars and symbols |

### What this gives in numbers

We measured these runs on x86. Every symbol has one-minute bars in a CSV file,
and the strategy is a small one. "Number" is `total_bytes`. "Used" is the most
memory that the program had. 1 MB is 1,000,000 bytes here.

| Bars of each symbol | Other symbols | `pineforge-run`: number | used | `run_json.py`: number | used |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 100,000 | 0 | 144 MB | 19 MB | 225 MB | 69 MB |
| 100,000 | 1 | 150 MB | 25 MB | 231 MB | 75 MB |
| 100,000 | 5 | 174 MB | 47 MB | 256 MB | 97 MB |
| 100,000 | 10 | 204 MB | 75 MB | 287 MB | 125 MB |

The number is above what a small strategy uses. It has to hold for every run of
the strategy. So it also counts a full stack, the most that one call of a script
can take, and 64 MiB for the stores and for what the script makes. This room is
nearly the same for every number of bars.

The Python program `scripts/run_strategy.py` has no plan. It takes about as much memory
as in 1.16.0: 47 MB in the middle of 11,060 runs. Three of these, charts of days with
the bar magnifier, take over 10 MB more than there, 66 MB at most. They do so while the
program reads the finer file, before the strategy starts.

### What an order, a lot and an exit cost {#memory_record_sizes}

Waiting orders, open lots and the exits on them lie in memory while there is room for
them: 256 MiB without a limit, and with one [a share of it](#memory_process). More of them
go to a work file. "Record" is what one of them takes, without its texts. "Number" is what
one more of them adds to `engine` in the [plan](#memory_plan). All sizes are bytes in a
64-bit build of this version:

| One more | Record | Number |
| --- | ---: | ---: |
| Waiting order of a script | 360 | 2,244 |
| Waiting order of a native program. A trail is one too | 360 | 5,464, and 2,940 after the first 4,096 |
| Open lot of a script, in its four lists | 496 | 2,248 |
| Open lot of a native program, in its three lists | 464 | 1,744, and 24 more with `NativeReportPolicy::KernelRecorded` |
| `strategy.exit` on one open lot | 816 | 2,908 |
| `strategy.exit` call, once for all its lots | 344 | 3,164 |
| Member of a group, such as an `oca_name`, beside its order or exit | 80 | 336, and 456 for an exit, in the rows above already |
| Native order that waits for its entry to fill, and this entry | 32 each, and up to 288 to find its number | 960, in the row of a native order already |

* **Why the number is higher.** A list that grows holds its old and its new rows for a
  moment. So the plan takes up to three records for one. It also counts every order and
  every exit as the member of a group.
* **One price can reach all of them.** Each order and each exit on a lot then has its turn.
  The list of these turns adds 1,180 to 2,360 bytes for each. The table doesn't have them.
* **A large book counts in two places.** The plan counts these lists for all that can ever
  stand, and for one price that reaches all of it. A full book at rest takes little more than a
  quarter of that. So `engine` counts the first 64 MiB of them. When they are larger than 256
  MiB, it adds half of what is above that, up to 256 MiB in all. The rest counts as files, in
  `live_work_bytes` of the [formula](#memory_formula_file). That is also where a run with a
  limit puts the rows that find no room in memory. The next two points count in `engine` in
  full.
* **Events name lots.** The event of a close that a native program binds to its lots, with
  `BindOpenings` or `BindCohort`, lists each of them that is open. For this the plan adds up to
  19,456 bytes for each lot, as if every event in memory were such a close. A run with a limit
  needs far less, because it writes them to a work file as soon as their lists have 32 KiB. In
  a script the plan adds as much for each `strategy.exit` call, and twice as much once.
* **Long texts come on top.** In a script an id or a comment of more than 15 characters adds
  its length and up to 72 bytes for each copy: six copies for an order, three for a lot,
  eight for an exit on one lot and five for a `strategy.exit` call. The events in memory
  have such texts too. That is 0.5 MB once for 40 characters. The number of a native
  program has room for texts of 64 characters already.
* **How many are counted.** A script counts one waiting order for each order call in its
  code, and one more. Its open lots are `pyramiding`, one more for each `strategy.entry`
  call and up to 1,000 more with `strategy.order`. Every `strategy.exit` call counts on
  each of them. With `pyramiding=100`, two entries and two exits all of this is 1.1 MB. A
  script that makes its ids while it runs counts 1,000 waiting orders, 1,000 open lots and
  1,000 exits. That is about 17 MB. With a `max_unfilled_orders` of your own it counts so
  many orders and exits instead.
* **The most that can wait.** Without a `max_unfilled_orders` of your own a run ends at
  more than 100,000 waiting orders and `strategy.exit` calls. So many orders take 36 MB,
  and 72 MB while their list grows.

### What can go above the number

A script can make things while it runs, such as names of orders or long texts.
The plan counts each of them up to a fixed size. `open` names the ones that this
script may take further, for example `"open":{"engine":"session texts, ids or comments"}`.
Most strategies show at least one of these words. That is normal.

| Words in `open` | The run can go above the number when |
| --- | --- |
| `exit names`, `exits on open lots` | the script makes exit names at run time, and more than 1,000 exits are in place. When `max_unfilled_orders` is set, all of that number count as exit names, and only the exits on open lots can be more |
| `session texts` | the script makes a session text at run time, and it has more than six windows |
| `text patterns` | a pattern of `str.match` is longer than 1,024 characters |
| `open lots` | `strategy.order` has more than 1,000 lots open. A native host without `max_open_lots` always shows these words, and then the plan counts none of its lots |
| `ids or comments` | an id or a comment is longer than 64 characters |
| `waiting orders` | the script makes order names at run time, or the strategy is a native host, and more than 1,000 orders wait. When `max_unfilled_orders` is set, all of that number count, and this can't happen |
| `objects of the script's own types, texts in lists` | the script keeps objects of its own types, or long texts in a list, and they need more than the free room. The words also stand here when a setting took [the end](#memory_script_ends) of the script's arrays or matrices away |
| `removed drawings` | the script calls `line.copy`, `box.copy` or `label.copy`. The strategy then keeps every drawing of that kind that it has made, because a copy can still ask for a removed one. In a long run they go to a work file, which `files_bytes` does not count. Count 150 bytes for each line or box, and 170 bytes and three times its text for each label |

A native program makes its orders while it runs, and nothing names them before.
So its plan counts 1,000 waiting orders, the trails among them, and `waiting orders`
is in `open`. When the program sets `max_unfilled_orders`, all of that number count.
Orders that wait for their parent to fill are not among them. Nothing limits their
number, and their rows go to work files that `files_bytes` does not count.
The plan counts as many open lots as `max_open_lots` allows. Without that setting it
counts none, and `open lots` is in `open`. Each lot has room in one list of a
`BindOpenings` close and in one cohort. When several closes wait with different lists, or a
lot is in several cohorts, each further list takes up to 16 bytes for a lot, which no
number has. A label or comment counts at 64 characters, so `ids or comments` is always
there.

A word in `open` is not an error. It says that the plan can't rule this place
out. `"open":{}` says that the plan found no such place. A run with a
[limit](#memory_process) never takes more private memory than that, whatever `open` says.
If a run ends with `out_of_memory`, start it again with a larger limit.

Arrays, matrices and maps have [an end of their own](#memory_script_ends). The plan
counts each array of the script up to the end that the run has. Without an end it
counts 100,000 elements. What does not fit of a matrix or a map goes to work files.

Beside the bars that it reads, a request takes the same room in a long run as in a short
one, in memory and in files. That holds for a request in a function or a loop too.

### Work the number out without the program {#memory_formula_file}

An app can show the number while its user still picks symbols and dates. It does
not need the program for that. After you compile a strategy, save its plan once:

```bash
pineforge-run --so strategy.so --memory-plan > strategy.memory.json
```

Add the settings that the run will have, but no bars. The file is small. Its
`formula` holds the factors of these sums:

```text
n = chart_bar_bytes    x bars of the chart
  + closed_trade_bytes x closed trades
  + feed_bar_bytes     x bars of all other symbols
  + own_feed_bar_bytes x bars of the chart symbol's own feeds
  + aux_bar_bytes      x bars of the auxiliary feed
  + symbol_bytes       x other symbols
  + feed_bytes         x feeds in the index

total_bytes = fixed_bytes + n + n / spare_divisor

files_bytes = the size of all bar files
            + (chart_bar_work_bytes + chart_bar_report_bytes) x bars of the chart
            + (closed_trade_work_bytes + closed_trade_report_bytes) x closed trades
            + feed_bar_room_bytes x bars of all other symbols and of own feeds
            + aux_bar_room_bytes  x bars of the auxiliary feed
            + live_work_bytes + live_report_bytes

container_disk_bytes = container_fixed_bytes + n + n / spare_divisor
container_bytes      = container_fixed_bytes + n + n / spare_divisor + files_bytes
```

Use whole numbers and round each division down. Raise the two numbers of a
container to whole MiB. The results are then exactly the numbers that the program
prints. The jailed profile has [sums of its own](#memory_closed).

Count like this:

* Every bar of every symbol counts at the finest timeframe that is loaded,
  whatever the target timeframe is.
* A closed trade is a count of its own. Take as many as the chart has bars, or
  [the number that you say](#memory_closed_trades) to the run.
* The feeds of the chart's own symbol are feeds in the index too.
* An auxiliary feed counts at least as many bars as the chart has. The engine
  keeps the chart's bars once more beside it.
* A bar file counts with its real size. If you only know its bars, take
  `bar_file_bytes` for each of them. That is the size of a binary file. A CSV file
  is larger.
* The factors are for CSV files whose lines have up to 64 KiB, as nearly all files do. If a
  line of yours is longer, name its file in the command when you save the plan. Then
  `fixed_bytes` and `container_fixed_bytes` have room for that line.
* `live_work_bytes` and `live_report_bytes` count once, for any number of bars. They are
  for the orders, open lots and exits that can stand at one moment, so they follow
  `pyramiding` and `max_unfilled_orders`. The small files have 1 MiB for these, so both
  are 0 for most strategies.
* The library (`--so`) and the generated source (`--generated-cpp`) lie in the
  container too. Their sizes are a part of `container_fixed_bytes`.

**An example.** A chart and ten other symbols have 1,051,200 one-minute bars
each. That is two years of a market that never closes. The strategy is a small
one, and the names of its orders are short and written in the script. Its library
has 12,300,000 bytes and its generated source 36,000. Its file from `pineforge-run`
has 131,072,000 as `fixed_bytes` and 155,990,912 as `container_fixed_bytes`:

| Part | Sum | Bytes |
| --- | --- | ---: |
| The chart | 48 x 1,051,200 | 50,457,600 |
| The bars of ten other symbols | 56 x 10,512,000 | 588,672,000 |
| Ten other symbols | 262,144 x 10 | 2,621,440 |
| Ten feeds | 32,768 x 10 | 327,680 |
| `n` | the four rows above | 642,078,720 |
| `n / spare_divisor` | 642,078,720 / 50 | 12,841,574 |
| `total_bytes` | 131,072,000 + 642,078,720 + 12,841,574 | 785,992,294 |
| `container_disk_bytes` | 155,990,912 + 642,078,720 + 12,841,574 = 810,911,206, raised to 774 MiB | 811,597,824 |
| All bar files, binary | 48 x 11,563,200 | 555,033,600 |
| Work files and report for the bars of the chart | (128 + 64) x 1,051,200 | 201,830,400 |
| Work files and report for one closed trade on every bar | (552 + 640) x 1,051,200 | 1,253,030,400 |
| Work files for ten other symbols | 8 x 10,512,000 | 84,096,000 |
| `files_bytes` | the four rows above | 2,093,990,400 |
| `container_bytes` | 810,911,206 + 2,093,990,400 = 2,904,901,606, raised to 2,771 MiB | 2,905,604,096 |

Take the factors from your own file. Those of `run_json.py` are larger for a
symbol, for a feed and for the work files.

**Save the file again** when one of these changes:

* the script, the version of PineForge, the image or the kind of machine;
* `pyramiding`, `max_unfilled_orders`, `close_entries_rule` or `calc_on_order_fills`;
* the inputs and overrides that you pass, the syminfo file or the facts of a
  symbol, because their texts count;
* `--memory-limit`, `--outputs` or `--generated-cpp`;
* the way of the report: a report sink, a report channel, `--metrics-only`, a
  selected window (`--report-policy`) or the jailed profile.

These need no new file: the number of bars and of closed trades, the symbols and
their feeds, the timeframes, the dates, the time zone and the bar magnifier.

## What happens at a limit {#memory_limits}

The rows of the engine can leave memory: closed trades, the equity curve, the history of
orders, waiting orders, open lots and their exits, and the rows of the report. When their
room is used up they go into work files, and the run goes on. Bars, the script's lists, and
names and texts of more than 15 characters stay in memory as long as they can. When they
need more than a limit for the whole program leaves, they [go to files
too](#memory_heap). A run never goes on with a part of the result missing.

| You set | With a disk for the work files | Without one, so that files are memory too |
| --- | --- | --- |
| Nothing | The rows take up to 1 GB and the script's maps 0.3 GB, and what is more goes into work files. In a container with a limit [the run stays inside](#memory_container), and what has no room there goes to files too. When the machine is full, the system ends the program, and no message says why | The same, but sooner, because the work files count too. In a container with a limit both programs warn on standard error before the first bar |
| [`--memory-limit`](#memory_total) | Fewer rows stay in memory and more go into work files. It ends no run | The rows leave the program, but not the memory. So this limit saves nothing |
| [`--process-memory-limit`](#memory_process) | The rows get what the other parts leave. When these need more than the limit, they [go to files too](#memory_heap), and the run goes on | The files come on top of it, because it holds the program alone. Where the system has limited the container, the run keeps both inside its number, as with [`--container-memory-limit auto`](#memory_container). The run goes on and says so on standard error. It ends with `out_of_memory` when the program needs more than the limit |
| [`--work-file-limit`](#memory_work_files) | When the files need more than your number, the run ends with `run_resource_quota_exceeded`. With `auto` it goes on and says so | The same |
| [`--container-memory-limit`](#memory_container) | The files take nothing of it, however many they are, and [the program has all of the rest](#memory_container_disk). When the program needs more than that, its own memory [goes to files too](#memory_heap), and the run goes on | One limit for the program and its files. When one of them needs more than its share, the run ends with `out_of_memory` or `run_resource_quota_exceeded` |
| `--profile jailed` with [its area](#memory_closed) | The work files lie in this area, which is memory. When they need more, the run ends with `report_sink_failed` and `reason="arena_exhausted"` | The same |

Each of these codes comes with exit status 1. The message names the limit and the option to
raise. The memory limit of a backtest is refused only where the program, its bars and 12 MiB
to work in find no room. That happens before a bar is read, and
`minimum_bytes` in the error is the smallest one that is accepted. A disk that gets full
ends the run too, with `scratch_io_failed`, or with `report_sink_failed` when it was
writing the report. So does a work file that can't be read back: a run finds that when it
needs what lies there, and always before it hands over its result.

## Keep the whole program inside its number {#memory_process}

Add `--process-memory-limit auto` to the run, or set
`PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES=auto`. The run then takes its own number,
`total_bytes`, as its limit. To set another limit, write a number of bytes in
the place of `auto`, in decimal digits. The flag wins over the variable. This
works on Linux.

```bash
pineforge-run --so strategy.so --ohlcv chart.csv --input-tf 1 --script-tf 60 \
    --symbol-feeds index.json --process-memory-limit auto
```

* **The result stays the same.** Every limit that is accepted gives the same
  trades and the same report.
* **The smallest limit costs most runs little, and a few of them much.** We ran our 311
  strategies on 416,792 one-minute bars. With the smallest limit half of them
  took at most 0.1 seconds longer, and none more than 0.7. The longest one took 5.1
  seconds, 5.0 without a limit. But a run that works on more than the limit has room for
  reads and writes its files again and again. On 200,000 bars a script with 30,000
  waiting orders took 102 seconds there, 12 without a limit. One that reads 24 series up
  to 4,800 bars back took 50 seconds, 3 without. With `auto` both took as long as without
  a limit. So take `auto` unless memory is scarce.
* **Only a limit without room for the program, its bars and 12 MiB to work in is
  refused.** What a run could need at the worst is no reason to refuse it: what finds no
  room [goes to files](#memory_heap). A refusal comes before a bar is read.
  `setting_rejected` gives `input="process_memory_limit"`,
  `reason="value_below_minimum"` and `minimum_bytes` in decimal digits. Any
  limit from `minimum_bytes` upwards is accepted.
* **Files that are memory come on top.** This limit holds the program alone. Where the
  files of the run are memory too, also in a folder that only looks like one on a disk,
  nothing limits them. When the system has limited the container, it holds both, as with
  [`--container-memory-limit auto`](#memory_container), and a smaller number of yours stays
  the most that the program gets. The run goes on, and one line on standard error says which
  of the two it is. A number of bytes [for the files](#memory_work_files) beside this limit
  holds them too. The jailed profile has its files inside the number.
* **At the limit the run goes on.** Linux gives the program no more private memory
  than the limit. What a script makes beyond it [goes to files](#memory_heap), and
  the result stays the same. Only where that can't be done the run ends with
  `out_of_memory` and exit status 1. The message names the limit, its parts, the
  words of `open` and the option to raise. The run never goes on with a part of
  the result missing.
* **A lower limit of the host stays.** The program never raises a limit that the
  host has set.

The limit is shared like this. Everything but the engine's stores is counted
first, and then each store with its smallest size. A smaller limit than that gives
the stores no less. Of what a limit leaves above it, half stays free, but no
more than 16 MiB. This room is for what the script makes beyond the
[counted sizes](#memory_plan), such as long texts. The tables of waiting orders,
open lots and exits take half of it at most, on top of what the plan counts for
them. More rows go to a work file. The
[engine's stores](#memory_total) get the rest, up to their default sizes. What they
leave of a large limit goes to these tables too, up to 256 MiB in all. So with
`auto` 16 MiB stay free, and the stores get 48 MiB more than their smallest
sizes. With `--memory-limit M` they get up to M bytes: `auto` and
`--memory-limit 67108864` give the stores exactly 64 MiB.

At a limit near the smallest one the stores get 4 MiB more than their smallest sizes in
any case, if what the program has no room for can [go to files](#memory_heap) and you set
no number of bytes for the work files. With the smallest sizes alone a script that trades
all the time would read and write its files dozens of times for each trade.

**A new name for every entry costs time at a small limit.** A run keeps the name of every
lot that it has opened, because the order in which one call closes several lots hangs on
all of them. A name that comes back adds nothing. But a script that gives every entry a new
one, such as a name with the bar's number in it, fills a table that grows with the run. Near
the smallest limit we counted 7 reads and writes of its files for each trade with 50,000 such
names, and 14 with 200,000. When the stores had 16 MiB above their smallest sizes it was less
than one, and with 64 MiB no more than without a limit. So take `auto` for such a script, or
let its names come back.

**Long names of many orders end no run.** A name or a comment of up to 15 characters
lies in the row of its order or lot. A longer one takes memory of its own, up to 112 bytes
for 40 characters. These texts have what the plan counts for them and the other half of the
free room. When they need more, rows make room for them and go to the work file. When that
is not enough either, the names take more than their share, and the run goes on. At a limit
for the whole program they [go to files too](#memory_heap).

Both programs count the [jailed profile](#memory_closed). `pineforge-run` cannot
combine the plan, the limit, the [limit for a container](#memory_container), the
[record](#memory_record) or
[`--work-file-limit auto`](#memory_work_files) with `--bench`, `--report-replay`,
`--metrics-only` or `--trade-text`. Its plan also refuses `--report-sink-fd`,
`--capabilities-json` and `--validate-window-only`. `run_json.py` refuses the plan
together with `--validate-window-only` or `--run-phase-fd`.

**CSV bars can come through a pipe,** also beside the plan, both limits and the record. The
program has to read them twice then: once to count them, and once to load them. So it writes
them into a work file first, which is as large as the bars and is gone before the strategy
starts. That takes a disk. In a container without one, with
[`--work-files memory`](#memory_no_disk) and in the jailed profile, bars from a pipe are
refused beside these options. Where [nothing tells](#memory_container_disk) whether the folder
of the work files lies on a disk, say so with `--work-files disk`.

A strategy library can be too old to count its memory. A run with a limit or with
a record then ends with `strategy_library_incompatible`, `reason="setter_missing"`,
in both programs. So does a plan of `run_json.py`. A plan of `pineforge-run` has
null in the place of every sum. Compile the strategy again.

### When a script needs more than the limit {#memory_heap}

A script can keep far more than its limit has room for: long lists, objects, texts. That
does not end the run. When the program finds no more memory under `--process-memory-limit`,
or under [the limit of its container](#memory_container), it writes what lies there into
files in the folder of the work files, and goes on. The
system reads each part back when the script touches it again. All trades and the whole
report are the same as without a limit, to the last digit.

**What it costs in time.** While there is room, nothing: the program does nothing for this
before its memory is used up. After that the script decides:

* A script that adds to its lists and mostly reads the newest values pays for one way to
  the disk.
* A script that jumps about in lists of several times its limit runs much slower, because
  it waits for the disk again and again. We measured a small program that fills 1 GB of
  lists and texts, reads all of it and writes it anew. It took 3 seconds without a limit. With
  a limit of 32 MiB it took 8 seconds on a machine that had memory left for its files. In a
  container of 64 MiB, on a network disk, it took 2 minutes.

**Where it works.** On Linux, with a disk for the work files: in a backtest of
`pineforge-run` or `run_json.py`, and in [a live run](#memory_live). A host of your own that
has set `RLIMIT_DATA` for itself has it too, while it has one thread. A run ends with
`out_of_memory` as soon as its memory is used up

* in a program of your own that has a second thread, or one that runs several strategies
  side by side;
* where the work files are memory too, with `--work-files memory`, and in the jailed
  profile, because none of these has a disk;
* when the disk is full, or when these files need more than a number of bytes that you gave
  to `--work-file-limit`. With `auto` they don't count;
* with `PINEFORGE_HEAP_FILES=off`, which keeps all of it in memory.

These files have no name and are gone with the program. The [record of the
run](#memory_record) says how much went there. A backtest keeps the last 64 MiB of that
disk free of them as long as it can, because its work files and its report need room there
too. In a host of your own the pages stay shared with a child process that comes from
`fork()`. So let such a child start another program at once.

### Keep the work files inside a limit {#memory_work_files}

A run writes work files: the rows that do not fit into the engine's stores, and
the rows that its report is made from. Those of `pineforge-run` have no name and are
gone with the program, so the run does not wait until they have reached the disk.
`--work-file-limit` with a number of bytes limits them, and so does the variable
`PINEFORGE_WORK_FILE_LIMIT_BYTES`. The flag wins over the variable.
In a container that keeps its files in memory use [one limit](#memory_container) for
the program and its files instead. This one is for a disk with little room:

```bash
pineforge-run --so strategy.so --ohlcv chart.csv --input-tf 1 --script-tf 60 \
    --symbol-feeds index.json --process-memory-limit auto --work-file-limit 2000000000
```

With `auto` in the place of the number nothing is limited. The run compares its files with
all the room that the plan has for them, work files and report together. When they take more,
the run goes on, and one line on standard error says how much it is. If the run has made more
closed trades than the plan has room for, that line names the
[option for their number](#memory_closed_trades). Bars that come through a pipe go into a file
first, where the run counts them, so the disk needs room for their text. Without it the run ends.
When the files of the run are memory, nobody can count such bars before the run. Then there is no
plan, and the line says so.

* **The result stays the same.** A run inside its limit gives the same report.
* **At the limit the run ends.** It ends with `run_resource_quota_exceeded` and
  exit status 1. The message names the limit and the option to raise.
* **Don't set it for a live run.** The files grow for as long as the run lives, and
  at the number it ends, whatever position it holds, and sends nothing for it. It
  goes on from its ledger when you start it again with a larger number or without the
  variable, with real orders as step 6 of
  [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
  says. `pineforge-live` has no option `--work-file-limit`, though the message names it.
* **Every file that the run makes counts:** those of the engine and those of the
  program, with the rows of the report and, in `run_json.py`, its finished text.
  The bar files do not count, nor does a file that was open before the run. The file for
  [bars from a pipe](#memory_process) counts until the strategy starts.
* **The count is taken from the blocks in use,** so a file with holes counts only
  what is written. The engine and the program each look before they write, and
  again before about 1 MiB more is written. So a run can use up to about 1 MiB
  more than its limit before it ends.
* **The jailed profile refuses this limit.** Its work files lie in the
  [scratch area](#memory_closed), which has a size of its own.

A strategy library from before this limit does not know it. It runs without the
limit, and nothing says so. Compile the strategy again.

### Keep a record of each run {#memory_record}

`--memory-record FILE`, or the variable `PINEFORGE_MEMORY_RECORD`, writes one
line of JSON after the last byte of the report. It works with a limit and
without one, and also when the run ends with an error. It does not change the
report. The sizes in this line are made up:

```json
{"version":1,"number_bytes":91234567,"limit_bytes":91234567,"peak_bytes":61234567,"chart_bars":100000,"feed_bars":[40000,7000],"trades":25000,"open_places":4,"code":null}
```

| Key | What it says |
| --- | --- |
| `number_bytes` | `total_bytes` of the plan for this command |
| `limit_bytes` | The limit of the run, or null without one. In a container it can be the one that the run [keeps by itself](#memory_container) |
| `peak_bytes` | The most memory that the program had, as Linux counts it (`VmHWM`). In the jailed profile add `scratch_arena_high_water_bytes` of the report |
| `chart_bars` | The bars of the chart |
| `feed_bars` | The bars of each other symbol, in the order of the index, all its feeds together |
| `trades` | The closed trades of the report, or null when there is no report |
| `open_places` | The words of `open` as bits, 0 when there are none |
| `code` | The code of the error, or null |
| `moved_bytes`, `moves` | Only when the limit left no more room: so much of the program's memory [went to files](#memory_heap), in so many steps. This says why a run was slow |

A number is null when the run ended before it was known. Without a limit
`peak_bytes` can be above `number_bytes`, because the stores then have their
default sizes.

The tables of very many orders and lots lie in a work file. The pages of it that one
bar reads are in `peak_bytes` too, so it can be above the limit. The same holds for memory
that [went to files](#memory_heap). The system can take
these pages back at any time, so they never end a run.

On ARM the engine doesn't hand memory back to the system during a run. Some Linux
kernels handle that wrongly. `peak_bytes` can be above the limit there, because
pages of the work files stay in it until the files are closed.

The file is made empty when the program starts. So it also tells how a run ended:

* **One line:** the run came to its end, well or with an error.
* **An empty file:** the program was ended from outside, for example by the
  system.
* **No file:** the program never started.

A file that cannot be written is refused at the start. In a container, name a file
in a folder that you mounted. Otherwise the file is gone with the container.

## Give a run a container of the right size {#memory_container}

A container without a disk, as on Cloud Run, keeps every file in its memory: the bar
files, the work files and the report. With a disk only the program needs memory. One
setting keeps a run inside either of them:

1. Take the number from the [plan](#memory_plan), or [work it out](#memory_formula_file):
   `container_bytes` without a disk, `container_disk_bytes` with one. Give the container
   that much memory.
2. Set `PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES=auto` for the run. The option
   `--container-memory-limit auto` says the same and wins over the variable.

`auto` is the limit that the system has set for the container. Without one the run
is refused. Then write the memory of the container in bytes in the place of `auto`.

Without a setting a run still looks for the limit that the system has set for its container.
With its files on a disk it stays inside that limit by itself: what has no room in memory
[goes to files](#memory_heap). So a small container costs time, not results, and nothing is
refused for it. The container only has to hold the program itself, the price bars and 12 MiB
to work in. Only when the disk is full too, the run ends with `out_of_memory`. If you set a
memory limit yourself, the smaller one of the two holds, and the engine's rows get the room
that yours gives them.

Where its memory can't go to files nothing holds the run inside: when it needs more, the
system ends it. The image then says so on standard error; without it no message says why.
There the engine's rows get the room that fits into the container, and more of them go into
the work files. Where the work files are memory, the run says so before the first bar, in one
line on standard error, and goes on. A program of your own that imports `run_json.py` and
calls it in its own process isn't held inside either. Such a program can start children with
`fork()`, and they would share what lies in the files.

Give a container one of these numbers only when nothing else runs in it. A service
in the same container needs its own memory on top. With a report channel a second
program watches the run. So ask for the plan with the options of that channel. The
plan counts 48 MiB for that program and for a third one, which checks rows that go to a
descriptor. The two took 38,900 KiB at most in 96 samples. A jailed run was not measured.

In the image, `PINEFORGE_MEMORY_PLAN=1` prints the plan in the place of the run.
The chart is then optional.

### Let the files of a run lie on a disk {#memory_container_disk}

Files on a disk take nothing of the container's memory, however many they are, because
the system can write them out at any time. So they have no share, and only a full disk ends
a run because of them. The program has all of the container but 12 MiB for the system, the library
and the generated source, and beside a report channel the 48 MiB of its programs. In a
container of `container_disk_bytes` that is `total_bytes`, the same limit that
`--process-memory-limit auto` sets.

* **A script that needs more goes on.** What the program keeps in memory [goes to files
  too](#memory_heap) then, and the result stays the same.
* **Name the disk with `TMPDIR`.** The work files go there, and so does the copy that a
  report channel keeps.
* **The run looks where its files lie,** and so does its plan: in the folder of the work
  files, in that of a report that goes into a file, and in that of a `--report-sink`. When one
  of them is memory, all files count, as in a container without a disk. Of the bar files
  each one that is memory takes its own size, and no other does.
* **When nothing tells, the files count.** Not every system shows where a file lies, and in
  a folder that is full the run can't try it out. The run then says so on standard error and
  goes on. If it is a disk, set `--work-files disk` or `PINEFORGE_WORK_FILES=disk`.
* **A run waits for a slow disk.** What it has written counts in the container until it is on
  the disk. So in a container with a limit a run that writes faster than the disk has to wait
  for it. It takes longer then, and the result is the same.
* **A very small container needs a quick disk.** We measured a script that keeps 10,000 orders
  waiting and 10,000 lots open, over 800 bars. In containers of 96 and 128 MiB it took 18
  seconds, in one of 64 MiB 25 to 37, and in one of 48 MiB 33 to 54, each time with the same
  report. In 48 MiB the disk wrote 3.4 to 3.8 GB meanwhile, about 3,000 requests and 70 to
  100 MB a second, so a slower one makes such a run longer.
* **A bucket that is mounted as a folder is no such disk.** The program that mounts it can
  keep what you write there in the memory of the container.

### Write nothing to a disk {#memory_no_disk}

`--work-files memory` keeps every file in memory that a run makes for itself: the work files
and the rows and the text of its report. It does so on every machine, also on one with a disk.
`PINEFORGE_WORK_FILES=memory` says the same, and the option wins over the variable. The word
for the usual way is `disk`.

```bash
pineforge-run --so strategy.so --ohlcv chart.csv --input-tf 1 --script-tf 60 \
    --symbol-feeds index.json --work-files memory --container-memory-limit auto
```

A container of `container_bytes` has room for all of it, so nothing of the run goes to a
disk. In the plan `container_disk_bytes` is then the same number.

* **The report stays the same.** In a smaller container the run can end with an error, which
  names the size that holds it. It never goes on with a disk.
* **Use it with the limit for the container.** `--process-memory-limit` holds the program
  alone, and these files are memory that comes on top of it.
* **What you name yourself stays where you name it:** the bar files, a report that goes into
  a file, the rows of `--report-sink` and the record of the run. `--spill-dir` names a folder
  for work files, so it is refused beside this option.
* **In the image** the compiler and the start script then keep their own files in `/dev/shm`,
  which is memory too. Docker makes this folder 64 MiB large. When the compiler finds no
  space there, start the container with `--shm-size=256m`.
* **In a host of your own, in C or C++,** set the variable before the run starts. The engine
  reads it for each run. The report sink can then lie in memory too: name a file in
  `/dev/shm`, or `/proc/self/fd/N` for a descriptor N from `memfd_create`.
* **It needs Linux.** A system with swap can still move memory to its disk. Docker has no swap
  for a container whose `--memory-swap` is the same as its `--memory`.
* **An older strategy library does not know this setting.** Both programs then end with an
  error. With `--report-sink-fd`, and in a host of your own, its files go to the disk and
  nothing says so. Compile the strategy again.

A quota of the host counts files on its disk, so the setting is refused beside one. The
[jailed profile](#memory_closed) has its files in its scratch area, and there it changes nothing.
A live run needs its ledger on a disk. The variable moves only the engine's own work files
there.

### How a container is shared {#memory_container_shares}

Without a disk the program and its files share the container. First comes what the program
has with the smallest sizes of its stores, 64 MiB less than `total_bytes`. With it come the bar
files, the library and the generated source, and 12 MiB for small files, for the shell
that starts the program and for the pages that the system needs for itself. The
program and the files of the run share the rest:

* **In a container of `container_bytes`** each has what the plan names for it. The
  program has `total_bytes`, the limit of `--process-memory-limit auto`, and the files
  have room for as many [closed trades](#memory_closed_trades) as the plan counts.
* **In a larger container** each also gets half of what is left over. So a larger
  one helps a script with long lists, and a run with many trades too.
* **In a smaller container** each gets half of the rest, and no more than the plan
  names for it. What one of them can't use goes to the other. Where there is no rest,
  the files have 4 MiB, and the program has what the other parts leave.

The plan with this limit prints both shares. A run keeps to these rules:

* **A container is refused only where the program, its bars and 12 MiB to work in find no
  room** beside the other parts. That happens before a bar is read. The
  message names the size to order first, `container_bytes`, with its numbers for closed
  trades. Behind it stands the size below which no run starts,
  `container_refused_below_bytes`. `setting_rejected` gives
  `input="container_memory_limit"`, `reason="value_below_minimum"` and that second size
  as `minimum_bytes`. Every size from there on is accepted. But below `container_bytes` a
  run can end because its files or its orders need more than their share. With a disk the
  first size is `container_disk_bytes`, and the second one is smaller by the bar files.
* **When a share is used up, the run ends,** unless [the program's memory can go to
  files](#memory_heap). It ends with `out_of_memory` or
  `run_resource_quota_exceeded` and exit status 1. The message names the share and
  the size of the container. When it is smaller than `container_bytes`, the message
  names that size too. In the [jailed profile](#memory_closed), and when the copy for a
  report channel is the first to need more than its share, it asks for the plan: the same
  command with `--memory-plan` names the size. Start the run again in a larger container.
* **Every work file counts,** also one on a mounted disk while another file of the run is
  memory. When all of them [lie on a disk](#memory_container_disk), none does.
* **A report that goes into a file counts too.** Its size is known before its first
  byte. If it does not fit beside the files that are still there, the run ends
  without a byte of it.
* **A report channel has a share too.** The program that watches the run keeps a copy
  of the report until it is whole. The files of the run give up a part of their share
  for that copy, `report_channel_limit`. A run whose copy needs more ends without a
  byte of its report. The message names this share and the size of the container.
* **The limit stands alone.** It sets the limits of the program and of its work
  files, so it can't be combined with these two.
* **It is for the run alone.** The compiler, which the image starts first, does not
  follow it.

### How many trades a run can close {#memory_closed_trades}

Nobody knows before a run how many trades it will close. So the plan has three numbers
for the container without a disk, and three for the files:

| The run closes | Container | Files |
| --- | --- | --- |
| no trade | `container_bytes_without_trades` | `files_bytes_without_trades` |
| one trade more | `container_bytes_per_trade` on top | `files_bytes_per_trade` on top |
| `closed_trades`: one on every bar of the chart | `container_bytes` | `files_bytes` |

In the [example](#memory_formula_file) the container needs 1,576 MiB without a closed
trade, 1,192 bytes more for each, and at most 2,771 MiB, for a trade on each of the
1,051,200 bars. When you know that a run closes fewer, multiply, add, and raise the sum
to whole MiB. That is 1,593 MiB for 15,000 trades.

You can also say the number, smaller or larger, to the plan and to the run:

```bash
pineforge-run --so strategy.so --ohlcv chart.csv --closed-trades 15000 --work-file-limit auto
```

`PINEFORGE_CLOSED_TRADES=15000` says the same, and the flag wins over it. The number
changes the room for files: `files_bytes`, the container without a disk, the scratch
area of the jailed profile, and what `--work-file-limit auto` compares with. It ends no run
by itself.

A plan with your number of trades is exact, and the sum above can be 1 MiB more. In the
jailed profile take the plan. Its scratch area has whole MiB and a least size, so the
sum can be far more there, or up to 2 MiB less.

* **When the room is used up in a container without a disk, the run ends** with
  `run_resource_quota_exceeded`. If it had made more closed trades than have room, the message
  says so and names the option. On a disk the run goes on.
* **Rows that go back need no room.** A run with a [report sink](#memory_sink) gives
  the rows of its closed trades back when it has published them, if the script never
  reads its closed trades. `trade_rows_returned` is then true, and
  `closed_trade_work_bytes` is 216 bytes smaller, or more with long names. Both programs
  make such a sink for a report. In the jailed profile a run has one only with
  `--report-sink-fd`.

### The room for the files

`files_bytes` says how large the files of a run can get. A bar file counts with
its own size. The room for the work files and the report is one closed trade on
every bar of the chart, over the whole period, or [the number that you
say](#memory_closed_trades). When the script makes names at run time, or a name has more
than 15 letters, each trade has room for its names. On top comes once what waiting
orders, open lots and their exits can hold at one moment, also when all of them fill on
one bar. A usual run writes much less. We measured these sizes with one-minute bars:

| Bars | Work files | Report |
| --- | ---: | ---: |
| 100,000 bars of one symbol | 12 MB | 6 MB |
| 1,051,200 bars of one symbol | 126 MB | 66 MB |
| 1,051,200 bars of each of eleven symbols | 170 MB | 75 MB |

A run that closes more trades than the chart has bars can need more room: [say how
many](#memory_closed_trades). So can a script that takes back several orders on every
bar and places them again, when none of them fills for most of the run. In a container without
a disk, or with a number for `--work-file-limit`, such a run ends with
`run_resource_quota_exceeded`. Start it again in a larger container, or with a larger number.

**The exits of an open lot.** For each open lot the plan counts one exit from every
`strategy.exit` in the script. That is the most that can wait at once, not what a usual
run takes. With `close_entries_rule = "ANY"` the plan counts more, because every lot can
carry its own closes: one from each `strategy.close` and `strategy.close_all`, and one
from a margin call. A `strategy.close` whose name the script makes up as it runs can also be
a call of its own for every lot, and the plan counts these calls.

**An example with many orders and lots.** A script makes the names of its orders at run
time, none longer than 8 letters. It has one `strategy.exit`, and `max_unfilled_orders`
is 10,000. So 10,000 orders can wait. All of them can fill on one bar and leave 10,000
open lots with an exit each. The plan of `pineforge-run` counts 380 MB as
`live_work_bytes` for that and 6.4 MB as `live_report_bytes`, for any number of bars.
With 200 bars the container needs 614 MB without a disk and 228 MB with one:

| `max_unfilled_orders` | `live_work_bytes` | `live_report_bytes` | `container_bytes` | `container_disk_bytes` |
| ---: | ---: | ---: | ---: | ---: |
| 1,000 | 29 MB | 0.6 MB | 199 MB | 169 MB |
| 10,000 | 380 MB | 6.4 MB | 614 MB | 228 MB |

The plan counts the most that can stand at once, with every list just grown. A run takes
less: with 2,000 orders, lots and exits at one moment we measured 24 MB in files, where
the plan counts 60 MB. Set `max_unfilled_orders` and `pyramiding` no higher than the
strategy needs.

A run on every history tick has a list in its report with a row for each bar of
the chart. The plan counts these rows in the work files and in the report. In the
jailed profile and with `--report-sink-fd` a run makes no other file for these rows: the
report reads their text from the engine's work files, a piece at a time. Only in the
jailed profile does `total_bytes` count all of it, because the work files lie in the
scratch area there, and that is memory.

A disk makes the container much smaller. In the [example](#memory_formula_file) it
takes 774 MiB with a disk and 2,771 MiB without one.

The work files go to `TMPDIR`, else `/tmp`. If that is a tmpfs or ramfs, both
programs take `/var/tmp`. If that is one too, they refuse the run. This also
holds on a machine without a disk. With [`--work-files memory`](#memory_no_disk) a run needs
no folder.

A folder can be memory without looking like it, as in a container without a disk. A run
finds out before the first bar when it has a limit for the program or for its container, when
it counts [bars from a pipe](#memory_process), or when it has no limit in a container that has
one: it writes up to 8 MiB into a file there and sees where Linux counts them. The file is gone
again at once.

### The jailed profile {#memory_closed}

With `--profile jailed` a run writes no file. Its work files lie in a scratch
area. That is a sealed memory file that the caller makes and names with
`PF_SCRATCH_ARENA_FD` and `PF_SCRATCH_ARENA_BYTES`. The area is memory, so it is a
part of the number.

1. Ask for the plan with `--profile jailed`, before there is an area.
2. Make the area with exactly `scratch_area_bytes`.
3. Start the run with `--process-memory-limit auto`.

If you ask again when the area is there, the plan is the same.

[One limit for a container](#memory_container) works here too. Give it to the plan and
to the run, in the place of `--process-memory-limit`. The plan then names a
`scratch_area_bytes` that fits into this container. The run takes the area as it is,
and the program has all that the container leaves. Send the report of such a run into
a pipe: 4 MiB are left for files outside the area. A report channel is a pipe too. With
one it is 2 MiB, and the copy of the report has its own share.

To [work the numbers out](#memory_formula_file), save the plan of this profile. Add
the scratch area to `n`. Everything else in the sum for `n` stays:

```text
scratch_area_bytes = work_file_fixed_bytes
                   + chart_bar_work_bytes    x bars of the chart
                   + closed_trade_work_bytes x closed trades
                   + feed_bar_room_bytes     x bars of all other symbols and of own feeds
                   + aux_bar_room_bytes      x bars of the auxiliary feed
                   + live_work_bytes

n           = the sum for n + scratch_area_bytes
total_bytes = fixed_bytes + n + n / spare_divisor

files_bytes          = the size of all bar files, and with a report channel
                     + chart_bar_report_bytes    x bars of the chart
                     + closed_trade_report_bytes x closed trades
                     + live_report_bytes
container_bytes      = container_fixed_bytes + n + n / spare_divisor + files_bytes
container_disk_bytes = container_bytes
```

Raise `scratch_area_bytes` to whole MiB. If it is below
`scratch_area_least_bytes`, take that number.

Without a report channel, `chart_bar_report_bytes`, `closed_trade_report_bytes` and
`live_report_bytes` are in none of these sums. In `pineforge-run` they are already a part of
`chart_bar_bytes`, of `closed_trade_bytes` and of `fixed_bytes`. In `run_json.py` they are
then 0, because the report goes out in pieces. A channel keeps a copy of the whole report.

The area has room for one closed trade on every bar of the chart, or for [the number
that you say](#memory_closed_trades). A run that closes more can need a larger one. An area of
another size is taken as it is, and `arena` says how large it is. A run that needs
more than its area ends with `report_sink_failed`, `reason="arena_exhausted"`.
With a limit the message also names the `scratch_area_bytes` of this run.

### Compile in a step of its own {#memory_compile}

The [plan](#memory_plan) covers the run alone. If the same container compiles
and then runs a strategy, allow the larger of the two amounts. The compiler
finishes before the run starts.

Before starting `g++`, the image estimates peak memory from the size of the
generated C++ file and adds 10% to recommend a container size. If the container
limit is lower, the image prints the estimate, the limit and the recommended
size on standard error and goes on. If the compiler runs out of memory, the
error message repeats the estimate. In a container that has more than that,
it says instead that this strategy takes more than the container has.

We compiled five example strategies with the image's `g++` on one CPU in a
14 GiB container. Peak is the most memory the container used through the end
of compilation. Seconds cover `g++` alone. Each row gives the medians of
three builds. These are measured peaks and times, not minimum sizes or time limits.

| Pine lines | Generated C++ (bytes) | Peak (MiB) | Compile time (seconds) |
| ---: | ---: | ---: | ---: |
| 100 | 60,863 | 558 | 6.6 |
| 500 | 179,159 | 607 | 7.7 |
| 1,000 | 328,868 | 703 | 9.6 |
| 3,000 | 928,390 | 1,570 | 30.4 |
| 6,000 | 1,836,486 | 4,676 | 137.3 |

Use the size of the generated C++ as a guide. Adding 5,900 lines of comments
to the first script left the C++ at 60,863 bytes and changed the peak by less
than 1 MiB. In three otherwise similar 1,000-line scripts with 0, 8 and 32
`request.security()` calls, both the generated file and the peak grew with
each increase in requests.

**With a disk**, a smaller container can finish the same job more slowly.
The image can put part of the compiler's memory into files when the temporary
folder has at least 1 GiB free on disk. Use `TMPDIR` to name a folder on
that disk. In a separate test, a 3,000-line
strategy took 155 seconds in 1 GiB, 105 in 1.5 GiB and 77 in 2 GiB this way.
Without those files the system stopped the compiler in 1 GiB, and the same
strategy took 71 seconds in 2 GiB.

**To give only the compiler more memory**, compile once in a larger container
with `PINEFORGE_BUILD_ONLY=1`. Set `PINEFORGE_WORK_DIR` to the absolute path of
an existing empty folder. Reuse the library there for all runs of the strategy.

## Set one memory limit for the stores {#memory_total}

The engine keeps its rows in stores, such as the closed trades, the equity curve
and the order history. This limit is for the stores alone. For the whole program
use [the limit above](#memory_process).

Pass a whole number of bytes to `pineforge-run --memory-limit BYTES`, `run_json.py --memory-limit BYTES` or
`pineforge-live run --memory-limit BYTES`. All three also read
`PINEFORGE_MEMORY_LIMIT_BYTES`. The flag wins. Use the environment variable
with the release entry point. Write decimal digits without a sign, separators
or unit suffix. A runtime that does not support the setting refuses the run. A total that
is too small stops no run: the programs take the smallest one in its place and say so on
standard error.

From C, set the total before starting the batch or stream. For example:

```c
pf_cache_policy_entry_v1 entry = {PF_CACHE_KIND_TOTAL_MEMORY, 0, 67108864};
pf_cache_policy_v1 policy = {sizeof(policy), 1, 1, &entry, {0, 0}};
int status = strategy_set_cache_policy_v1(strategy, &policy);
```

Check `status` before running. The smallest total is **437,664 bytes**.
An explicit store size in the same descriptor takes precedence and is
deducted first. If the total is too small, `setting_rejected` gives
`input="cache_policy"`, `reason="value_below_minimum"` and `minimum_bytes`
as decimal digits. Use that number for the same set of entries. The engine
reserves each minimum and gives every store the same share of the rest, up to
its default size. Omit the total to use the individual defaults below. In a container that
the system has limited, `pineforge-run` and `run_json.py` then set the total that
[fits into it](#memory_container).

The limit covers the run's store windows together: order and fill history,
trade and account rows, the equity curve, state hashes, report construction
buffers, output and trace rows, request and calendar caches, script history, container caches and the shared
scratch pages. No store gets more than its default size. What is left over goes to
the tables of waiting orders, open lots and exits, up to 256 MiB, and the rest
stays unused. So a high limit does not make a run larger. To give one store
more, set that store with its own entry.

Overflow goes to local scratch storage and is read back when needed. This can
slow the run. It does not shorten history, cap orders or trades, or change
results, state hashes or continuation data. Results are the same with every
limit. A small limit takes longer.

The price bars, the program itself, waiting orders, open positions and the
script's own lists are not in this limit. They come on top, so the process uses
more than this number. The [plan](#memory_plan) counts them all, and the
[limit for the whole program](#memory_process) covers them all. Beside what is left
over, the tables of orders, lots and exits take no more than the plan counts for them
and half of what this limit has above its smallest total, up to 8 MiB. More rows go to
a work file, of which 1 MiB stays in memory from bar to bar. If you write your own
host, allow as well for these 9 MiB, fixed work buffers, up to 384 KiB of settings
changed during a live stream, pages the caller reads from a mapped report,
arrays of a second report held at the same time and one oversized row.

The limit for the run does not apply to the compiler. See [how much memory
compiling a strategy takes](#memory_compile).

Bar files are read in pieces, CSV files too. So a long file takes no more memory
to read than a short one. What stays are its bars: 48 bytes for each bar of the
chart and 56 bytes for each bar of another symbol.

With `--outputs`, `pineforge-run` writes the recorded times, series and events
into temporary files in the spill directory and copies them into the report.
That takes about 10 KB of memory for each series and about 1 MB more, whatever
the number of bars. It takes about as much disk space as the recorded part of
the report. The jailed profile has no spill directory. Without a report
descriptor it keeps the recorded part in memory as text.

The first report of a live run covers the whole history: every trade closed
before the start and one point for each bar. Its rows go to files beside the
ledger one at a time, so a longer history does not make it hold more text. While
it is read, the engine holds 112 bytes for each closed trade, above 64 KiB in a
scratch file that is mapped into memory. Later reports cover only new trades.

A script can build a new session text on every bar. The engine keeps at most 129
of these texts in parsed form, whatever the number of bars.

## On a Mac and on Windows {#memory_mac_windows}

PineForge is made for Linux. On a Mac with an Apple chip you can also
[run a strategy without Docker](mac-without-docker.md), with the ready library and
`run_json.py`; less of this page works there, as the end of this section says. In the image,
which runs with Docker on a Mac and on Windows
([how](https://github.com/pineforge-4pass/pineforge-release#on-windows-and-on-a-mac)),
every option on this page works as on Linux. Two things are different in it:

* **Docker runs a Linux machine of its own, and that machine has a size.** No container
  gets more memory than it has. Give it more than the `container_disk_bytes` of your
  largest run, and at least 1 GiB, which the image needs to compile a strategy. On a Mac
  the size is a setting of Docker Desktop. On Windows it is `memory` in the file
  `.wslconfig`, or a setting of Docker Desktop if that uses Hyper-V. The work files lie on
  the disk of this machine, so `--process-memory-limit auto` is the right limit.
* **A Mac with an Apple chip runs the image for ARM.** There `peak_bytes` in the
  [record of a run](#memory_record) can be above the limit.

A run on a Mac without Docker, with the ready library or with an engine that you build from
source there, can do less. `--memory-limit` works, and so does `--work-file-limit` with a
number of bytes. `run_json.py` refuses `--memory-plan`, `--process-memory-limit`,
`--container-memory-limit` and `--memory-record`; `pineforge-run`
and `pineforge-live`, which you build from source, refuse `--memory-plan` and
`--process-memory-limit`, and `pineforge-run` the other two too. For all of these a program
has to count its own memory, and only Linux shows it (`/proc/self/maps`). There is no build
for Windows itself.

## The memory of a live run {#memory_live}

A live run can name the memory that it needs before it starts. It can then stay
at or under this number for as long as it runs. This works on Linux:

```bash
pineforge-live run ... --memory-plan
pineforge-live run ... --process-memory-limit auto
```

`--memory-plan` prints one line of JSON and starts nothing. No bar is played, and
no ledger is opened or made. The strategy, the history and the options of the run
give the number. Closed trades, inputs and the length of the run do not raise it.

`--process-memory-limit` is a limit for the whole process: the program, the
strategy library, the engine with its stores, the report, the pages of the ledger,
the messages on their way and every thread. Write `auto` for the run's own number,
or a number of bytes. `PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES` says the same, and the
flag wins. A limit that is too small is refused with every part of the number,
before a ledger is made.

| Key | What it says |
| --- | --- |
| `program` | The program, its libraries and the strategy. What the process holds beside them when it starts, in steps of 8 MiB. A main stack of 8 MiB, 768 KiB for each of its own threads and 512 KiB for each request at a time |
| `bars` | 48 bytes for each bar of history with a converted strategy, because the engine keeps a copy. 0 for a native module |
| `reading` | What the start needs beyond the parts from `report` to `status`. The program reads the history and gives it back before those parts are used. So this is 0 up to about 840,000 bars |
| `engine` | What the engine needs beside its stores with this history. `engine_parts` names the parts |
| `arena`, `outputs` | 0: a live run has no scratch area and records no outputs |
| `report` | 5.5 MiB for two report documents with their files |
| `ledger` | 15 MiB for what SQLite keeps in memory. That is enough for a warmup whose report has up to about 10 GiB, such as forty million bars with a trade at every fourth. Each further GiB takes half a MiB more, which no part counts |
| `input` | 23 MiB for one input of 1 MiB with its events and its report. 12 MiB more when the feed comes whole with every request |
| `delivery` | 19 MiB with a receiver, for the queue of 8 MiB and the message that is sent |
| `web` | With a receiver or a feed URL: 4 MiB, 4 MiB for each list of certificates and 256 KiB for each request at a time |
| `status` | 1 MiB with `--status-file` |
| `spare` | 2 MiB and a fiftieth of the parts above, for the allocator |
| `stores` | What the engine's stores get under the limit, [shared out as in a backtest](#memory_process). Without a limit: what they would get with `auto` |
| `minimum_bytes` | The smallest limit that this run accepts: all parts above, with the smallest sizes of the stores. It is possible, but slow |
| `total_bytes` | The run's own number, which `auto` takes: `minimum_bytes` and 64 MiB. With `--memory-limit M`: all parts but the stores, M and 16 MiB |
| `container_disk_bytes` | The number for a container that has a disk for the ledger and the report's files, and in which nothing else runs: `total_bytes` and 12 MiB, raised to whole MiB |
| `files_bytes`, `container_bytes` | null. The ledger and the report's files grow with the inputs. So there is no number for a container that keeps its files in memory |
| `open` | What can still go above the number, [in the same words](#memory_plan) as for a backtest |

`program_name` names the program, and `process_memory_limit` is the limit when you
set one. The sizes in this table are counted, not measured. The stores share the
limit [as in a backtest](#memory_process). The [record](#memory_record), the option
[`--work-file-limit`](#memory_work_files) and numbers of bars in the place of a
file are for the backtest programs alone.

A run with a limit differs from one without it in these points:

* **The result stays the same.** Orders, state hashes, ledger rows and report
  lines are those of a run without a limit.
* **Events are a window.** Under a memory limit the event record of a native module
  is a window, whatever its own setting says. It is the window of
  `--native-event-retention window`.
* **The report lies in files.** The equity curve and the settled rows of the report
  go to files. A saved report above 1 MiB is stored as a BLOB with the same bytes.
* **Some options are refused,** because their memory grows with the inputs:
  `--native-event-retention commands` and `full`.
* **The ledger needs a disk.** A live run with a limit needs the folder of its
  ledger on a disk. A container that keeps its files in memory, as on Cloud Run,
  can't give it one.
* **A history from a pipe goes into a file first.** That file lies beside the ledger until the
  recorded inputs are played. When this folder is memory, such a history is refused.
* **The strategy is compiled with the current engine.** A system without `/proc/self/maps`
  refuses the option.

A script can still need more than was counted, at the places that `open` names, and
above all in lists that keep growing. So can one input that fills more than 256
orders, and an input of up to 1 MiB that is no feed event. The run goes on: what finds
no room under the limit [goes to a file](#memory_heap) in the folder of the work files.
Where that folder is no disk, the file lies in `/var/tmp` or beside the ledger. It has no
name and is gone with the program. Until then it keeps its room on the disk, as much as
the run needed at its largest. It never takes the last 64 MiB of a disk, because the ledger
and the other files of the run can lie there too. At a limit near the smallest one a run
with a long history needs room in this file for one copy of its bars, 48 bytes for each.

A strategy of your own must not go on in a child process that comes from `fork()`: both
would write into the same file. And it has to give back with `delete` what it took with
`new`, because `free()` ends the program here. What C code asks `malloc` for stays in
memory, inside the limit.

A script that writes over its whole list at every bar waits for the disk each time. We
measured one whose list grew to 480 MiB within 40 bars. It took 2.3 seconds without a
limit, and 64 seconds in a container of 220 MiB on a fast local disk. The same as a C++
program took 69 seconds in 192 MiB. Give such a run a container that has room for the list.

With a limit the program hands out its memory itself. To make one list or text and give
it back then takes about 45 nanoseconds and not 20. A test that fills maps, lists and texts
took a third less time all the same.

The run ends with exit status 1 when its memory is used up and that disk has no more room
for the file, or when nothing may go there: with `PINEFORGE_HEAP_FILES=off`, with
`PINEFORGE_WORK_FILES=memory` or under a limit for addresses (`ulimit -v`). One sentence
names the limit, every part, the option to raise and a folder that had no more room. The
input at hand is in the ledger whole or not at all. Start the same command with a larger
limit, and the run goes on from its ledger. An order that was sent and had no answer yet is
sent once more with the same idempotency key, as after every restart, and what the run missed
sends its orders then, too: with real orders read step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
first.

The system keeps copies of messages for open connections. They count for the
container, not for the process. A tool that shows the memory of the process counts the
pages of that file, too, so it can show more than the limit. The system takes them back
when it needs memory. On ARM it can show [more than the limit](#memory_record) also
without such a file.

## Text windows and migration {#memory_text_windows}

`CacheDefaults::TextWindows` names byte counts for individual transfers and
fixed workspaces. These constants add no fields to a run or to its hash.
Visitors deliver bytes in order. An explicit transfer size must be positive.
Consume each view before returning, keep the input stable until the visit
finishes and do not mutate the source from a callback. A chunk can end inside
a character or escape. Concatenate bytes before decoding. An empty value
can produce no callbacks; split always marks the end of each field.

| Setting | Bytes | What the bound covers |
| --- | ---: | --- |
| `chunk_bytes` | 4,096 | Default settings and scratch diagnostic slice. Maximum input, trade field and disk key slice. The companion keeps this much escaped run name and uses another such buffer when encoding. |
| `time_work_bytes` | 4,096 | The buffer for the text of a time pattern. A longer text passes through it in pieces. |
| `path_bytes` | 4,096 | Temporary scratch and runtime file name including NUL. The line writer retains at most this many path bytes, keeping an overlong path invalid. |
| `sink_path_bytes` | 65,537 | Primary path for comparison with the replay name, one byte longer than the longest permitted replay path. |
| `run_name_bytes` | 1,048,576 | Primary sink name. At this length the existing wire limit already rejects the string. The writer encodes into its header line and checks errors at header time. |

For checked settings, keep `Setting` for scalar metadata. To avoid an
owning option table, pass `checked_settings::SettingChoices` to `validate`,
`visit_description` or `describe_receipt`. Each `ChoiceTable` borrows a
vector or a context, count and lookup function returning one view. Keep
that view valid until the next lookup. A paged host supplies and budgets
its own table. `describe_receipt` counts first and writes directly to a
separate caller buffer on the second pass. Both passes must see identical
fields. The required count includes the terminal NUL. Integer parsing
keeps only a sign and 19 significant digits.

For long results, replace the owning call with `visit_str_format`,
`visit_str_format_values`, `visit_str_format_time`, `visit_str_split`,
`ScriptArray<std::string>::visit_string_i` or `DiskIdTable::visit_key`.
Formatting, split and array transfers use the [script string allowance](#memory_script_windows).
Strategy subclasses can use `visit_input_string`, `visit_open_trade_entry`
and, on the Pine host, `visit_presented_closed_text`. For a settled row,
`prepare_sink_trade` supplies numeric fields and a reader for
`LineWriter::write_trade_fields`. Use the reader before the next mutation.
The built-in sink still calls the virtual owning presenter. For multiple day
partitions a host can pass the same immutable parsed session calendar to
`make_multi_day_period_source` with matching feed text. The ordinary form
still owns its parsed calendar. These are transfer and cache bounds:
the caller's inputs, compatibility strings, owning arrays, parsed calendar,
exception messages and final output storage are separate.

## Where a run's memory lives {#memory_places}

| Place | What is in it | Grows with |
| --- | --- | --- |
| Process heap | The live orders and lots, the resident windows of the stores below, the resident parts of the strategy's containers (including map handles and their read caches), up to 256 MiB of the default script store, or with a [memory limit](#memory_total) a part of the script's share, and report rows that fit their allowance | See [what each store grows with](#memory_scaling) |
| Scratch backing | The spilled part of the trade ledger, the command journals, the order book, the id tables, the report chain and what the heap doesn't hold of the default script store (Pine maps). Without an arena these are unlinked files in a writable, disk-backed directory (`TMPDIR`, else `/tmp`; a tmpfs is refused), or files in memory with [`--work-files memory`](#memory_no_disk). In the jailed profile they live in the inherited arena (descriptor 5, a sealed memfd), which the host charges as memory | The run's own counts (including bars, closed trades, distinct ids, successor rows and map entries) |
| Input bars | The OHLCV arrays. The engine borrows them and copies nothing; they must outlive the run. `docker/run_json.py` maps a binary bars file privately, copy-on-write, so touched pages count toward its resident size | Input bars N |

The jailed/no-sink stdout route, J0, keeps the legacy result behavior: a FULL
result may retain `O(T)` closed-trade rows and its FULL report projection is `O(T)` in backing space. With a report sink and a script that never reads closed-trade history by index, closed trades below the published base are not retained in the arena or scratch file beyond the newest retired index and payload bytes per file, fewer than 4,096 bytes (about 20 trade descriptors); disk scratch is anonymous, unlinked and never reopened, while hosted arena bytes stay in the run-owned chunk until the run ends, and the bytes are released when the ledger is cleared or destroyed;
otherwise full history is kept (O(T)). Retirement requires the optional compiled-module symbol `strategy_reads_trade_history()` to return zero and the existing streamable policy; a missing or nonzero symbol keeps full history. A below-base read on a retiring run refuses with `engine_invariant`.

After the last result read, call `BacktestEngine::release_run_results()` in C++
or `strategy_release_run_results_v1()` in C to close the run's ledger, report,
and native journal scratch while keeping the handle. The closed trade count
stays available. Trade row, report, and journal reads refuse until the next
begin. Read or finalize the report first if you need the sink's output.

## Report memory: resident buffers, disk and the jailed arena {#memory_sink}

Without a report sink or a row limit, the equity curve uses **24 B per
script bar** plus vector spare capacity. A FULL report adds another 24 B
per point. Hash recording adds 8 B per bar and another 8 B in the report.
Recorded outputs use two time columns of 8 B each per output bar.

With a row limit, which the [memory limit](#memory_total) also sets, each
of those stores has its own byte allowance. Older rows go to scratch in batches. The current point, hash and times remain
editable even at zero bytes. A placement overtaken by a later command
needs a 24 B record until the journal retires its receipt. This history
can grow even in window mode if the reader stops acknowledging events.
The default live ratio reader can reuse the recorded curve's scratch
prefix; it substitutes the presented last point only while reading.

Each owning equity or hash array, including a selected capture, uses
heap storage if it fits and a writable scratch mapping otherwise. A
single point or hash fits even at zero. Arrays remain valid until
`free_report`. Their virtual address space and backing bytes still grow
with the row count. Allow for temporary transfer blocks, mapped pages
touched by readers and the operating system's file cache separately.

On the default sink route, the engine releases the resident vector and installs
a scratch writer (`equity_curve_` src/engine_report.cpp:2006-2009), keeping an editable
tail for reporting (`fill_report_sink_metrics_section`
src/engine_report.cpp:2300-2318).
The writer batches **2,730 points of 24 B**, within a **64 KiB** window
(`kScratchWindowPoints` src/report_scratch.hpp:20-22;
`ScratchCurveWriter::State` src/report_scratch.cpp:158-166).
Metrics re-read scratch through 24-byte point-cache lines plus one fixed 65,520-byte block workspace, included in `cache_control_bytes()`
(`compute_report_sink_metrics` src/engine_report.cpp:2275-2298;
`ScratchCurveWindow::State` src/report_scratch.cpp:276-349); backing misses adjacent to the previous lookup fill aligned blocks of up to 2,730 points; other backing misses and bypasses read one point.
This bounds resident equity-report buffers; the scratch backing and output
still grow with the run. The replay needs no descriptor of its own in a jailed run (the arena's inherited descriptor serves it) and exactly one transient anonymous file otherwise; a run leaves the process's descriptor count as it found it.

One line to install it, on an idle handle before the run (it returns 0 when
accepted):

```c
pf_report_sink_v1 sink = { sizeof sink, 1, "/path/report.sink", "run-1", NULL };
int status = strategy_set_report_sink_v1(handle, &sink);   /* fd form: strategy_set_report_sink_fd_v1 */
```

`NULL` for `scratch_dir` derives the scratch directory from the path's parent.
Three limits to know. The first successful attach of a sink descriptor also
attaches the environment arena if one is configured and sets `SIGXFSZ` to
`SIG_IGN` for the whole process (`include/pineforge/report_sink.h`, the comment
on `strategy_set_report_sink_v1`). A path sink must be a disk-backed regular
file: a non-regular file or, on Linux, a tmpfs or ramfs is refused with
`EINVAL`, and the jailed `run_json.py` profile refuses `--report-sink` paths, so
use `--report-sink-fd` there. The path setter and the fd setter are mutually
exclusive: either one replaces the other kind.
From `docker/run_json.py`, invoked directly (the release entrypoint forwards no
command-line flags; it passes `--report-sink-fd` only when `PINEFORGE_REPORT_SINK_FD`
is set), the same choice is `--report-sink PATH` (a file) or
`--report-sink-fd N` (an inherited FIFO or stream). With a sink the returned
report carries `NULL` trades and equity curve and the totals in its summary;
read the records from the sink. See [Report schema](@ref report_schema).

For a path sink, require successful report capture and a completed engine
receipt before accepting the file. A failed final sync leaves the receipt
incomplete and the writer tries to truncate the file to its last data record
(`write_trailer` at `src/report_sink_writer.cpp:573`).

The default **unjailed** `run_json` route, with a sink-capable module,
installs a temporary path sink (`_new_report_sink`
docker/run_json.py:6023; `_ReportSink` docker/run_json.py:6741).
The full equity curve is **not resident**: with disk scratch and no arena
attached, its resident equity-curve buffers are **O(1) in bars**.
Binary curve scratch on **disk** still costs **24 B per script bar**
(`flush` src/report_scratch.cpp:233-240):
**6 MiB at 262,144 bars** and **48 MiB at 2,097,152 bars**, calculated payload
sizes excluding other scratch and output.
The sink's `E` output and the default route's JSON artifact also grow with
the bar count: `_build_sink_report` docker/run_json.py:8414 supplies lazy
record arrays, and `_prepare_stream_report` docker/run_json.py:8196
serializes them to a temporary artifact. The final artifact's aligned I/O
window is fixed at **1 MiB** (`report_window` docker/run_json.py:7768;
`_json_temporary` docker/run_json.py:8200-8201).
Columns and spools select **1 MiB** or **64 KiB** windows from the per-run
budget below; the sink reader keeps its **64 KiB** window
(`_BoundedJSONFile.window` docker/run_json.py:7474;
`_UncachedSinkFile` docker/run_json.py:7683-7685;
`_JSONColumn` docker/run_json.py:7795).
Lazy serialization bounds buffers, not output bytes.
Python artifact windows share the per-run default budget
`_ARTIFACT_WINDOW_BUDGET_BYTES = 6 * 1024 * 1024` (**6 MiB**).
The final report's **1 MiB** window is reserved first, even though that file
is created last. The equity spool and trade spool receive large windows next,
then the open-time, close-time and event columns in creation order, then one
column per recorded output series in slot order. Each file receives **1 MiB**
while the remaining budget covers it; the crossing file and every later file
use the **64 KiB** class window. The sink reader keeps its own **64 KiB** page.
Peak artifact window memory is at most **6 MiB + 64 KiB × S + the 64 KiB
reader page**, where S is the run's actual declared series count, independent
of report size and trade count. Series are unlimited by default; 0 or omission
means unlimited. A positive N is an operator cap; if a declaration is refused,
its `max` is that operator-supplied positive N, and S cannot then exceed N.
Without a positive limit the allowance follows the strategy's declaration.
The 6 MiB budget and 1 MiB large window are default sizes, not refusals.
Window selection changes no output bytes.
The opt-in corpus RSS comparison (each producer's own peak) allows the sink
route to exceed the full route by **2.5 MiB + 2 × 1 MiB + 64 KiB = 4,784,128
bytes**: the fixed excess measured with 64 KiB windows (at most 1.86 MB, plus a
host-to-host swing), the two sink-only large windows of a run without recorded
outputs (the final report window is on both routes) and the reader page, with
no bar or trade term.
The test that checks the resident claim runs with a fixed minimal table
admission (one entry per table); the default bounded-memory table manifest,
which sizes the slab from the bar count, is outside this claim.

Whenever a scratch arena is attached (a **jailed run with `--report-sink-fd`**
always, and any other run that inherits one), curve scratch instead consumes
the **RAM-backed arena**, so those same **24 B per script bar are memory**.
The fd setter attaches the arena (`attach_from_environment`
src/engine_report.cpp:1867), and `ScratchFile::open`
include/pineforge/detail/scratch_file.hpp:749-758 selects it.
Linux jailed admission requires sealed memfd backing
(`strategy_require_report_scratch_arena_v1` src/c_abi.cpp:1678).
The hosting wrapper supplies `PF_SCRATCH_ARENA_BYTES`
src/scratch_arena.cpp:412-413.
The engine never resizes that backing (the sizing comment above `ScratchArena`
include/pineforge/detail/scratch_arena.hpp:82-121).
Arena allocation rounds to **1 MiB chunks**
(`kChunkBytes` include/pineforge/detail/scratch_arena.hpp:123;
`grow` src/scratch_arena.cpp:324-376); metadata and other stores are additional.
Bounded mapping windows do not remove that arena memory cost.
Exhaustion fails closed with typed `report_sink_failed`
(`ReportScratchIoError` include/pineforge/detail/scratch_arena.hpp:17-28),
reason `arena_exhausted` src/scratch_arena.cpp:257-261.
There is no RAM fallback (the comment on `ScratchFile`
include/pineforge/detail/scratch_file.hpp:512-518).

A **jailed run without `--report-sink-fd` has no sink at all**:
`_new_report_sink` docker/run_json.py:6023 returns `None`, so it retains
the native curve and owning FULL report copy described above. It does not keep
the report text. It serializes the document once without keeping the text, so
that everything that can still refuse the run does so before the first byte.
Then it serializes the document again and writes it to stdout in pieces of at
most 1 MiB, each trade and point read from the engine's arrays. State and arrays
are freed after the last byte. What stays for each bar are the bar itself (48 B)
and the two native curve arrays (24 B each). What stays for each trade are the
native rows (112 B), on the heap up to 3.9 MB and in the arena beyond it.
**"O(1) in bars" is not claimed for the jailed arena or the sink-off path.**
These report bounds also exclude input mappings, strategy histories and the
other stores listed on this page.

The native live runner, run with `--native-event-retention window`, keeps
neither its report's equity curve nor its settled report rows in memory in
proportion to the inputs it has processed. The bound is opt-in: by default a
module configured with `--native-config` keeps the whole event record its
configuration declares, as 1.13.0 did, and grows with the inputs.
Pass `--native-event-retention window` to keep memory bounded.
`--process-memory-limit` includes it and also sets an upper number for the whole
process ([the memory of a live run](#memory_live)). What this part says of a run
with `window` is true for every run with that limit, also with a converted
strategy.
For a module with the matching engine-layout
stamp, every mode (the default stream included, and a run without JSONL
output) holds the scalar members of the cumulative JSON document and the rows
of the newest input. Rows that a later input can no longer change are
serialized once and appended to anonymous files beside the ledger
(`SpooledReportArray` runner/report_spool.hpp:304), and a `--report-jsonl` line
is written to stdout from those files (`write_cumulative_line`
runner/main.cpp:1817) instead of being rebuilt from a retained document. The
first report carries every trade the warm-up closed, every point of the equity
curve and every state hash a module recorded: these rows go to those files one
at a time (`begin` runner/report.hpp:347), and the ledger compares, hashes and
stores the report from them (`verify_first_report`
runner/store.cpp:1831). With
`--native-event-retention window` only, the
curve for the exact ratios is the engine's binary curve scratch file, read
through one 64 KiB window, and the points the reader has taken leave the
engine's own vector as well (`LiveReportAccumulator` src/live_report.hpp:43);
a default run keeps that curve in memory, as 1.13.0 did, and creates no curve
scratch file. With `--memory-limit` a default run keeps the curve only up to its
share of that limit and then reads the engine's own record.
`--native-event-retention window` keeps only the unread window of the
kernel's event record (`keep_live_event_window` src/live_report.hpp:93);
without the option the runner does not call it and the configuration's whole
record stands. The run spec and every hash are the same either way;
`commands` keeps the whole command journal and every account row, and `full`
keeps every event, both growing with the inputs processed. Under the window a
polling host loses no command it acknowledges, and keeps no driver point or
account row; every event let go unread is counted per kind by
`native_events_dropped` (C: `strategy_native_events_dropped_v1`).
A report checkpoint above 512 inputs, and every checkpoint of a run with
`--native-event-retention window`, is folded through the same spooled arrays
(`read_full_report` runner/store.cpp:529), reading every report row from
cursor 0 where 1.13.0 started from the nearest earlier checkpoint; at the
boundaries K, 2K, 4K, ... the checkpoints up to 2^m·K read (2^(m+1) − 1)·K
rows in all, less than twice the last boundary's cursor. With `--native-event-retention
window` (`LedgerOptions::stream_large_checkpoints`), a payload above the 1 MiB
JSON frame is written into its row in pieces, at any cursor
(`write_report_checkpoint` runner/store.cpp:746) and stored as a BLOB with the
same bytes; under a ledger
byte budget that write is admitted whole first and then lets SQLite spill its
pages, so it does not wait in memory for its commit. Without the option the
payload is built as one string and stored as TEXT, as in 1.13.0. The report row
of cursor 0 does not need the option: above 1 MiB every run of a module with the
stamp writes it in pieces and stores it as a BLOB with the same bytes, because
SQLite takes a TEXT value only whole; up to 1 MiB it is TEXT. Under a ledger
byte budget it is admitted whole first, as such a checkpoint is. A checkpoint
over a first report above 1 MiB is folded through the spooled arrays too, and
one above 1 MiB is then written in pieces also without the option
(`prepare_report_checkpoint` runner/store.cpp:645). A report that is longer than
SQLite takes for one value, 1,000,000,000 bytes as it is usually built, lies in
rows of 1 MiB in a table of its own, `report_parts` (`StoredReportWriter`
runner/store.cpp:700), and takes no more memory than a shorter one. The rest of the ledger's
schema is unchanged (the column is declared `TEXT` and SQLite keeps each
value's own type), so `CAST(payload AS TEXT)` reads a BLOB payload as text.
The spooling, the checkpoint fold from cursor 0 and the settled rows'
memory-filesystem warning apply without any option for a module with the
stamp; the curve scratch file, the release of the engine's curve points (only
in a realtime stream) and the curve's memory-filesystem warning apply only
with `--native-event-retention window`. What grows with the run is on disk:
the ledger, the serialized settled rows (about the size of one cumulative
report), with `window` **24 B per report point** of curve scratch, and for a script the [saved state](../../runner/README.md#the-saved-state), two of them while a new one is written.
`--max-ledger-bytes` counts the ledger alone. The
engine's own scratch files (the spilled part of its trade ledger and its
command journals, among others) are not beside the ledger: they are unlinked
files in `TMPDIR`, or in `/tmp` when it is unset, so `TMPDIR` needs a
disk-backed directory with room for them (see
[What you can set](@ref memory_controls)).

A spool write that returns an error (a full disk, an exceeded quota, an I/O error), or that would take the file past the process's per-file size limit (`ulimit -f`, RLIMIT_FSIZE; read before the write, so a spool never raises SIGXFSZ), does
not stop the run: `ReportSpool` (runner/report_spool.hpp) keeps the bytes it could
not write, and every later one, in memory behind the bytes already in its file,
at the same offsets, and the runner prints one `warning:` line naming the
cause. The report bytes stay the same; from then on the settled rows grow in
memory as in 1.13.0, in every mode, `--native-event-retention window`
included. A checkpoint fold falls back the same way. Under a [process memory limit](#memory_live) nothing falls back, because rows in memory have no largest number. A failed write of the settled rows then ends the run with exit status 1, and a restart replays the ledger. A checkpoint fold that fails leaves out its checkpoint, which is recorded as a build failure, and the run goes on. The ledger and the curve scratch file are not covered: a write of either past the per-file size limit ends the process with SIGXFSZ unless the process ignores that signal (the ledger's does so in 1.13.0), and a failed write of the curve scratch file (written only with `window`) ends the run with exit status 1 before the input commits, and a restart replays the ledger; this is the `window` contract. A read error of a spool file (the files the cumulative `--report-jsonl` lines are written from; `cumulative report spool read failed`) is not covered either and cannot fall back, since the bytes are only in the file: it ends the run with exit status 1 after the input is durable, and a restart replays the ledger (1.13.0 read no such files).

This claim does not cover: a run without `--native-event-retention window`
(see above); a run whose spool fell back to memory (above); a module without the stamp, which keeps the
public-report path, its whole-report read at every input and, under
`--native-config`, the kernel's whole event record; the engine's closed trades
(`trades_`: a fixed window and cache in memory, older rows in the engine's
scratch files) and, with broker-state hash recording on, one 8-byte hash per
script bar (retained on this route, with older batches in scratch when
the row allowance is exceeded); the selected, sink and whole-array routes,
which can restore the curve in batches; a
ledger on a memory filesystem, where under `window` the curve scratch is refused and the
runner keeps the curve in memory with a printed warning, and the spooled rows
sit in that filesystem's memory with a printed warning (in every mode);
`--native-event-retention`
`commands` or `full`, which keep events that grow with the run; the `report`
export command, which folds the report as a tree; and the strategy's own
stores that the rest of this page lists.

`test_native_live_report_memory` checks it (`report_memory`
tests/test_native_live_report_cli.cpp:1261). The row drives the real runner's
default cumulative stream and default ratio interval, with
`--native-event-retention window`, on seeded inputs, on a
native test host that records one equity point per bar, at the sizes of
`PINEFORGE_REPORT_MEMORY_SIZES` (strictly ascending, at least two; the default
is 1,000, 10,000 and 30,000 inputs, bounded by the report bytes the row
reads, 2.67 GB measured at 10,000 inputs and about 24 GB at 30,000 by the
square of the input count; `PINEFORGE_REPORT_MEMORY_SIZES=1000,10000,100000`
runs the full-size proof: measured on a 128-core host in a Release build, it
read 268.6 GB of report lines and took 4,577 s
(4,455 s for the budgeted row), about 75 minutes), and prints `mem n=<N> peak_rss_kib=<K>`
for each completed size. On Linux it reads the runner's `/proc/<pid>/status`
`VmHWM` at the final committed input before releasing stdin EOF, then includes
any later peak from `wait4` for that exact child at exit; macOS skips with a
printed reason. Every size completes, however long it takes: no size is
omitted and no wait has a deadline. The row fails when the peak at the largest
size exceeds the peak at the size before it by more than a fixed 8 MiB
(32 MiB under AddressSanitizer), a constant with no per-input term, or when
the runner's own processor time per byte of cumulative output at the largest
size exceeds four times that at the size before it: a property of two sizes
measured by the same build, so the build kind cancels out. The time check
catches work per output byte that grows with the input count (a step
quadratic in the cursor on top of the output); it does not catch a walk that
is linear in the cursor at every input, because the output of each input is
linear in the cursor too.
These are the test's bounds, not RSS measurements.
On Linux for ARM the peak is printed and not compared.
`test_native_live_report_memory_budgeted` runs the same row under a finite
`--max-ledger-bytes`; both carry the ctest label `memory-flat`.
The time of one input is not flat, and cannot be while the bytes stay the
same: each cumulative line repeats every row so far, and the default exact
ratios walk the whole curve at every input.

For the plain `.bin` input route the input file is mapped, 48 B per bar of file
payload (`_map_bar_file` docker/run_json.py:1679), and the touched pages
count toward resident size as the run reads them. A read of the source sites
in `load_bars_bin` (docker/run_json.py:1773) finds no further per-bar copy of the chart, but
this page publishes no measured figure for the route and does not give the
reading as a bound; the sink and arena paragraphs above govern the report
bytes.

The sink-off jailed route serializes the report twice: first without keeping the
text, so a serialization error publishes no partial report
(`_prepare_report_json`, `docker/run_json.py:8287`), then straight to stdout in
pieces of at most 1 MiB (`_write_report`, `docker/run_json.py:4651`). The text
takes no memory that grows with the output. The run's state and arrays stay until
the last byte is out. Passing `--report-sink-fd` selects the fd sink before the
jailed no-sink fallback (`_new_report_sink`, `docker/run_json.py:6023`); stdout
then buffers only the bounded summary.

## The report-sink descriptor: what a caller passes and what it gets {#memory_sink_fd}

This section is for a host that starts the release container (or `docker/run_json.py`) and reads the
report from an inherited descriptor instead of a file. It states what the engine tree guarantees. A
statement the tree does not settle says so.

**Which image has it.** The environment variable `PINEFORGE_REPORT_SINK_FD` is read by the release
entrypoint only from engine 1.8.0 on (`docker/entrypoint.sh:1204`).
On a 1.7.0 image the entrypoint forwards no sink descriptor (the v1.7.0 `docker/entrypoint.sh` has no
such line): the variable is ignored without an error and the run produces its report as it does without
the variable. The flag
`--report-sink-fd N` of `docker/run_json.py` exists in both, so on 1.7.0 only a direct exec of
`run_json.py` can use the descriptor. The hub image runs `/opt/pineforge/entrypoint-dispatch.sh`, which
passes every argument that is not `hpo` to `/opt/pineforge/bin/entrypoint.sh`, the same file as
`docker/entrypoint.sh` (the dispatch script is in the repository of the image, not in this one). A caller cannot tell the sink support from a version string alone. The probe that
decides it is `grep -c REPORT_SINK_FD /opt/pineforge/bin/entrypoint.sh` (0 on 1.7.0, 1 from 1.8.0), or
the sha256 of that file against the release's `HARNESS-SHA256SUMS`. After a run, a descriptor that
received no header line, with the trade and equity arrays on stdout, means the variable was ignored.
`run_json.py --capabilities-json` (`_capabilities_main` at `docker/run_json.py:4734`) carries no
report-sink key, so it is not a probe.

The historical grep counts above do not identify newer builds: the build manifest also
mentions the variable (`docker/entrypoint.sh:273`). On those builds, check that the
entrypoint actually passes `--report-sink-fd` (`docker/entrypoint.sh:1204`), or compare
the installed file with the release checksum.

**What the caller passes.** A descriptor number N, open for writing in the process that executes the
entrypoint: a FIFO or an `AF_UNIX` stream socket. N is from 3 through `INT_MAX` and is not 5. A request
that breaks any rule below fails at argument validation, before any bar is read, as one failure line on
stdout with code `run_request_invalid` and exit status 2 (`_validate_sink_options` at
`docker/run_json.py:5962`):

| Refused | Why |
| --- | --- |
| N below 3 or above `INT_MAX` | outside the range |
| a value that is not an integer, an empty string included | the option is an integer option (`--report-sink-fd` at `docker/run_json.py:5296`), so the argument parser refuses it with the same code and exit status |
| N = 5 | the engine's scratch arena owns descriptor 5 (`PF_SCRATCH_ARENA_FD`) |
| together with `--report-sink PATH` | the file sink and the descriptor sink are exclusive |
| together with `--bench` or `--validate-window-only` | the descriptor carries one run's stream |
| N equal to `--run-phase-fd` | two streams on one descriptor (the release entrypoint never forwards `--run-phase-fd`) |

`--report-sink-format` says what the descriptor gets. Format 1 is the default: the text form, which the
paragraphs below describe. Format 2 is a small binary file; see "The binary form" below. The release
entrypoint has no variable for this option, so format 2 needs a direct start of `run_json.py` or
`pineforge-run`.

Through the release entrypoint a set value is forwarded as it stands, an empty string included, and
`run_json.py` applies the rules above. Whether the descriptor survives the entrypoint and dispatch `exec`
chain of a built 1.8.0 image is a property of the image, not of this tree; it needs a run in the built
image to confirm.

**Which numbers are free.** 0, 1 and 2 are stdio and 5 is the arena. The engine reserves no other
number: in particular 6 is not reserved. A host that gives 6 to its own sink and also passes 6 as the
`--progress-fd` of the HPO command line has chosen the same number twice, and the engine will not catch
it.

**Route.** The descriptor sink is chosen before the jailed check, so a jailed run that is given the
descriptor uses it (`_new_report_sink` at `docker/run_json.py:6023-6045`). A strategy library without the five descriptor-sink
symbols fails with the typed `symbol_missing` reason (same lines).

**What is written to the descriptor.** The `pf-report-sink/v1` stream described in
[Report schema](@ref report_schema): newline-delimited JSON, each line at most 1 MiB (`MAX_LINE_BYTES`,
`docker/pf_sink.py:32`), one header line, then equity (`E`) and trade (`T`) records, and when requested
the `O`, `V`, `K`, `X` and `H` records, then one trailer line
`{"trailer":"pf-report-sink","version":1,"counts":{...},"sha256":"..."}`. The sha256 covers the header
and every data line with its LF, not the trailer. The writer and the header are byte-identical in v1.7.0
and at main. `run_json.py` closes the descriptor after the run through the `close` method of `_InheritedSinkFd`
(`docker/run_json.py:6089-6103`), so a reader sees EOF.

**What stdout carries.** Only the bounded summary document: about 9 KB in the measured runs (9,274 bytes
at 2 M bars), with no trade or equity array. Do not use it to verify the stream: the stdout summary of a
measured jailed descriptor run carried no sha256 of the stream, so a caller has nothing there to compare
the trailer against.

The process entry reserves the caller's original stdout as a private report descriptor before argument parsing or
strategy loading (`_ReportOutput` at `docker/run_json.py:8771`; `_host_main` at
`docker/run_json.py:8976`). It redirects native fd 1 to fd 2, and writes the summary and every typed
failure through the saved descriptor. The native stream N stays on the descriptor supplied by the caller.
Isolation holds only when the harness keeps stdout and stderr separate. If they name the same file
(for example, with `2>&1`), the host writes one stderr line,
`report channel not isolated: stdout and stderr are the same file`, and continues the run and report
publication through the saved descriptor.
The host refuses a report descriptor that shares a number or open file with N, the phase descriptor, or
arena fd 5, using `run_request_invalid` (`_validate_report_fd_separation` at
`docker/run_json.py:8938`). The library can write the saved descriptor because it runs in this process.
The descriptor is non-inheritable, so exec'd children do not get it. Code that deliberately writes
through that file description can still affect the report. This transport arrangement isolates
ordinary native fd 1 output when the streams stay separate; it is not a security boundary.

Imported library calls write reports and failures to the current Python stdout without reserving or
redirecting descriptors (`_report_output` at `docker/run_json.py:8893`). Each call to the library entry
gets its own publication guard, so repeated runs remain independent (`_LibraryReportRun` at
`docker/run_json.py:8750`).

**When the report is complete.** The verified trailer is the completion marker, and EOF alone is not.
Read every record as provisional until the trailer's counts and sha256 equal what the reader counted and
hashed. The reader `SinkReader` in
`docker/pf_sink.py` does this check: its `_finish` rejects a count or sha256 mismatch and bytes
after the trailer (`SinkReader._finish` at `docker/pf_sink.py:402-420`), and a stream that ends without a
trailer raises `missing header or trailer`.

**The binary form.** With `--report-sink-format 2` the descriptor gets a [result file](@ref result_file):
the same rows in binary blocks, then the printed report byte for byte, then a last block. The program closes
the descriptor before it prints the first byte. The report has a `report_sink` here, with the rows of each
table and the check sum of all that stands in front of the report, so stdout does say what the stream has to
hold. The file is complete when its last block says that nothing follows and every check sum is right. The
two readers, `docker/pineforge_result_file.py` and `include/pineforge/result_file.h`, check that before they
give a value, and `docker/pineforge_sink_finalize.py` takes this form too. A strategy library that knows only
the text form is refused with `strategy_library_incompatible`; it has to be compiled again with this engine.

**When it fails.** A failure of `run_json.py` itself is one failure line on the reserved report channel
and exit status 1
(2 for the refusals above). The separate sink finalizer tool,
`docker/pineforge_sink_finalize.py`, has its own exit statuses: 0 complete and verified, 2 usage error,
3 malformed stream or host-profile refusal, 4 verification failure, 5 input or output failure, 6 end of input without a
trailer, 7 internal error, 8 `sink_exhausted` (the stream exceeds `--max-bytes`;
`sink_exhausted` at `docker/pineforge_sink_finalize.py:115-123`). Its output is provisional until
exit 0, and a consumer must discard everything it received on exit 3 to 8 (`PROVISIONAL` at
`docker/pineforge_sink_finalize.py:24-26`). The failure catalog maps exit 8 to `report_sink_failed`
with `reason` `sink_exhausted` (`sink_exhausted` at `docker/run_failure_codes.json:1271`). A sink failure carries code `report_sink_failed` and a `reason`
from the closed list of the catalog (`report_sink_failed` at `docker/run_failure_codes.json:1211`):
`arena_exhausted`, `arena_io`, `arena_backing`, `scratch_io`, `sink_io`, `sink_peer_closed` and
`sink_exhausted`. Only some reasons carry sizes: `arena_exhausted` carries `high_water_bytes`,
`arena_bytes`, `claimed_bytes`, `store` and `needed_bytes_lower_bound`, `sink_exhausted` carries
`sink_bytes` and `cap_bytes`, and every other reason carries `reason` alone, a closed reader included.
A write error while `run_json.py` prepares the report in scratch is raised as `RunFailure` with
`scratch_io` (`docker/run_json.py:8212-8213`); it is not a write to the descriptor. `sink_peer_closed` is also raised when the descriptor setup itself
finds a closed peer (`EPIPE`, `ECONNRESET` or `ENOTCONN`, with the message "report sink fd setup
failed"; `RunFailure` at `docker/run_json.py:6131-6134`). The descriptor then holds records without a
verified trailer, and a caller treats it as absent. The engine writer loops a short write to completion,
retries `EINTR` and fails on a zero-byte write with `EIO`. On a nonblocking descriptor it waits with
`poll` on `EAGAIN`, and a closed peer shows as `POLLERR` or `POLLHUP` (`wait_writable` at
`src/report_sink_output.cpp:85-92`); on a blocking descriptor the write itself fails with `EPIPE`, as
measured below (the write loop of `flush` at `src/report_sink_output.cpp:137-175`). Sockets use `send`
with `MSG_NOSIGNAL`. A FIFO host must ignore
`SIGPIPE` for a closed reader to become `report_sink_failed` ([ABI stability](@ref abi_stability)
states this: Python ignores it by default, a C host calls `signal(SIGPIPE, SIG_IGN)`). In a measured run with a reader that
closed early, on a FIFO and on an `AF_UNIX` stream alike, `run_json.py` exited with status 1, was not killed
by a signal (the write failed with `EPIPE`), wrote one failure line with code `report_sink_failed` and
`reason` `sink_peer_closed`, and left stderr empty; the reader's prefix had no trailer. A reader that read
to EOF got exit status 0 and a complete verified trailer.

## What you can set {#memory_controls}

| Control | Kind | Default | What it does |
| --- | --- | --- | --- |
| `--memory-plan` | flag of `pineforge-run`, `run_json.py` and `pineforge-live run`; Linux | off | Prints the memory of a [backtest](#memory_plan) or of a [live run](#memory_live) and runs nothing |
| `PINEFORGE_MEMORY_PLAN=1` | environment, read by the release entry point | unset | Prints the [plan](#memory_container) in the place of the run |
| `--process-memory-limit auto` or `BYTES`, `PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES` | flag of `pineforge-run`, `run_json.py` and `pineforge-live run`, or environment; Linux | no limit | One limit for the whole program, for a [backtest](#memory_process) or a [live run](#memory_live). Where the work files of a backtest are memory, they come on top of it |
| `--work-file-limit auto` or `BYTES`, `PINEFORGE_WORK_FILE_LIMIT_BYTES` | flag of `pineforge-run` and `run_json.py`, or environment | no limit | [One limit for the work files of a run](#memory_work_files). The engine reads the variable, so a number in it holds in every host; `auto` is for these two programs and limits nothing: they say when the files take more than their plan has room for. Beside a scratch area the engine does not count |
| `--work-files disk` or `memory`, `PINEFORGE_WORK_FILES` | flag of `pineforge-run` and `run_json.py`, or environment, which every host and the image read; Linux | `disk` | Where the files lie that a run makes for itself. With `memory` [nothing goes to a disk](#memory_no_disk) |
| `--container-memory-limit auto` or `BYTES`, `PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES` | flag of `pineforge-run` and `run_json.py`, or environment; Linux | no limit | [One limit for a container](#memory_container): for the program, and for its files where these are memory. It stands in the place of the two limits above |
| `PINEFORGE_HEAP_FILES` | environment, which every host reads; Linux | unset: with a disk, inside your number for the work files | `off` keeps the program's own memory out of [files](#memory_heap), so a run that needs more than its limit ends. With `on` a number for the work files doesn't count what goes there |
| `--memory-limit BYTES`, `PINEFORGE_MEMORY_LIMIT_BYTES` | flag of `pineforge-run`, `run_json.py` and `pineforge-live run`, or environment | the default size of each store, or [what fits](#memory_container) into a container with a limit | [One limit for all stores](#memory_total). A smaller number than 437,664 counts as 437,664 bytes |
| `--closed-trades N`, `PINEFORGE_CLOSED_TRADES` | flag of `pineforge-run` and `run_json.py`, or environment | one for each bar of the chart | [How many closed trades](#memory_closed_trades) have room in the files that the plan counts, and so in every limit for them that is `auto` |
| `--memory-record FILE`, `PINEFORGE_MEMORY_RECORD` | flag of `pineforge-run` and `run_json.py`, or environment; a file | none | Writes [one line about the run](#memory_record) when it is over |
| `PINEFORGE_COMMAND_SCRATCH_MAX_BYTES` | environment, positive decimal `uint64` | unset | Limits nothing since 2.0.0. Until 1.16.0 it capped the command store alone, not all that a run writes. To limit all of it, use `PINEFORGE_WORK_FILE_LIMIT_BYTES` or `--work-file-limit`, with a number of its own: [one limit for the work files](#memory_work_files). A malformed value still fails the run with `scratch_configuration_invalid` |
| `PINEFORGE_COMMAND_SCRATCH_DIR`, `TMPDIR` | environment, a directory | `TMPDIR`, else `/tmp` | Without an arena the first scratch owner selects the run's directory. A command store uses `PINEFORGE_COMMAND_SCRATCH_DIR` if set. Later stores share the run file. `--spill-dir` sets the directory for engine scratch and unlinked report temporaries. A tmpfs or ramfs is refused. |
| `PF_SCRATCH_ARENA_FD`, `PF_SCRATCH_ARENA_BYTES` | environment | none | The inherited arena: descriptor 5 (only 5 is accepted) and its size in bytes, in whole 1 MiB chunks (under 1 MiB is refused). A run that crosses it fails with `report_sink_failed`, reason `arena_exhausted`, and the failure carries a lower bound of the bytes needed |
| `PF_SCRATCH_WINDOW_BYTES` | environment | 32 MiB | Total cap on the arena bytes mapped at one time, rounded down to whole pages. Mapped pages count toward the resident size while mapped |
| `pf_scratch_tables_v1` through `strategy_set_scratch_tables_v1` | descriptor of eleven maxima | disk tables; with `bounded_memory`, the policy values of [Scratch tables](@ref scratch_tables) | Sizes the fixed slab. A run uses `R` only. The other ten maxima belong to tables that are removed: leave them at zero. Exceeding `R` fails the run with `scratch_capacity_exceeded` |
| `strategy_set_scratch_live_order_ids_limit_v1` | active IDs, `uint64_t` | 0 (no separate limit) | Optional maximum on live cohort IDs in bounded scratch. The jailed runner accepts `--limit-live-order-ids` (`docker/run_json.py:5351`). The limit does not resize the slab |
| `--limit-ta-lookback N` or `PINEFORGE_LIMIT_TA_LOOKBACK` | maximum bars back for series-length TA; captured at strategy creation (`pf_ta_lookback_limit_set_checked`, `include/pineforge/pineforge.h:2660`) | unlimited | History grows with observations. A positive N allows a window of N + 1; a longer request fails with `pine_runtime_limit`. The flag overrides the environment, including when set to zero for unlimited history (`add_argument` at `docker/run_json.py:9894-9899`). This bounds the lookback, not process memory |
| `--limit-array-elements N`, `--limit-matrix-elements N`, `--limit-map-pairs N`, or their variables | flags of `pineforge-run`, `run_json.py` and `pineforge-live`, or environment (not for `pineforge-live`) | the ends that TradingView has | Where [each array, matrix and map of the script ends](#memory_script_ends) |
| A report sink (`strategy_set_report_sink_v1`, `strategy_set_report_sink_fd_v1`) | setter | none | Streams the trades and the equity curve to the sink instead of keeping them in the report. See [Report schema](@ref report_schema) |
| `--spill-dir DIR` | `docker/run_json.py` flag (`docker/run_json.py:5309`), available only when `run_json.py` is invoked directly: the release entrypoint forwards no command-line flags | the system temporary directory, then `/var/tmp` if disk backing is required | The writable directory for engine scratch and unlinked report temporaries when no arena is attached. The jailed profile refuses it |
| `--profile jailed` or `PINEFORGE_RUN_JSON_PROFILE=jailed` | `docker/run_json.py` flag (`docker/run_json.py:5345`) or environment (`environment_profile` at `docker/run_json.py:5213`); the release entrypoint forwards the environment form only | `unjailed` | Selects the bounded-memory table backend and the inherited arena for the Python host. It is the scratch profile of the engine run, not a read-only container: the entrypoint itself still compiles in `${TMPDIR:-/tmp}`. Every executed success report carries `diagnostics.run_profile` (`"jailed"` or `"unjailed"`) and `diagnostics.scratch_arena_jailed` (true only when the jailed profile ran and the arena admission succeeded; `_add_scratch_arena_diagnostics` at `docker/run_json.py:5803-5808`); the marker records the checked profile and the admission, not an independent check of operating-system confinement |
| `PINEFORGE_REPORT_SINK_FD` | environment, read by the release entrypoint (`PINEFORGE_REPORT_SINK_FD` at `docker/entrypoint.sh:1204`) | unset | When set, the entrypoint passes `--report-sink-fd <value>` to `run_json.py`, so the report records stream to that inherited descriptor. `run_json.py` validates the value: a descriptor number from 3 through `INT_MAX`, not 5, not combined with `--report-sink`, not in a benchmark run (`PINEFORGE_BENCH`), not in a validate-only run and not the same number as `--run-phase-fd` (`_validate_sink_options` at `docker/run_json.py:5962`); a refusal is a `run_request_invalid` failure with exit status 2. Unset, nothing changes |
| `pf_cache_policy_v1` through `strategy_set_cache_policy_v1` | optional bytes per supported cache kind, per handle | [default budgets](#memory_defaults) | Omitted kinds use defaults; explicit zero bypasses caching. Nonzero ledger bytes must convert to 1–1,048,576 decoded entries; other kinds bypass below one line. A cold read uses backing. Settings freeze at run admission; an idle replacement affects the next run. A standalone C++ ledger also accepts an optional row budget through its constructor or `TradeLedger::set_cache_rows`, including zero to bypass. |
| Calendar projection and recorded-tape pages | C++ overloads | 256 KiB per calendar column and per recorded tape | Selects optional resident payload and complete shared read-through-cache metadata, allocated lazily; zero, sub-page sizes and optional allocation failures read from the provider through bypass. Production projections up to one transfer page stay in memory; larger projections use the report-sink scratch directory or its default. Each active read has a separate fixed transfer page. Logical rows and raw-array ownership are unchanged; see [Feed projection readers](../feed-projections.md) |
| Resident event and row limits of the command journal and order book | implementation constants | fixed constants (next section) | The optional cache policy does not resize these fixed workspaces or cap retained history. The journal's resident-event threshold and the book's resident-row limit remain fixed |
| `PF_SCRATCH_ARENA_JAILED` | environment, exactly `1` or `0` | unset | Read with the arena variables by `ScratchArena::attach_from_environment` (declared at `include/pineforge/detail/scratch_arena.hpp:142`, defined in `src/scratch_arena.cpp`). `1` additionally requires the attached arena to be a sealed memfd at attachment, else the attach fails with `EINVAL`; `0` or unset adds no requirement (a direct attach may then use ordinary files); any other value fails with `EINVAL`. The separate admission call `strategy_require_report_scratch_arena_v1` requires a sealed memfd on Linux whatever this variable says (stated in the comment on the `ScratchArena` class in `include/pineforge/detail/scratch_arena.hpp`; see [Scratch tables](@ref scratch_tables)) |

## Fixed resident bounds {#memory_fixed}

These are the engine's default sizes and fixed workspaces. The sizes bound the
resident part of each store; the part that spills grows in the scratch backing.
Supported optional caches can use the policy below; their retained data remain
in backing.

| Store | Resident bound | Bytes per entry | Spills to scratch |
| --- | --- | --- | --- |
| Trade ledger (`TradeLedger`), descriptor window | 64 rows (`kResidentRows`) and a fixed payload tail of the same size | 216 B per row descriptor (`kRecordBytes`), so 13,824 B for the rows and 13,824 B for the tail; the four strings of a row are variable | Retiring sink runs erase published rows and return complete head chunks, keeping at most one head chunk per extent plus the unsealed suffix; each head retains fewer than 4,096 B of the newest retired index and payload bytes per file until the next zero-fill block completes or the chunk holding them is returned; other runs retain 216 B plus text per closed trade |
| Trade ledger, percentage averages | One set of sums and counts for each of three row prefixes: the sealed rows, the rows before the descriptor window, and all closed rows | Three fixed folds and one row ordinal in `sizeof(State)` | Reads use the complete fold without reading rows. Rewinds and changes to the percent or profit sign of older rows may replay descriptors from the sealed prefix to preserve the original order of addition. |
| Trade ledger, read cache | The [default byte budget](#memory_defaults) has room for 728 full pages of 256 slots on LP64. The first read creates the pointer table. At this default a run keeps the newest rows, three pages of them at first, and has two more pages for a reader of older rows. When readers come back to rows that had to go, it keeps more of the newest pages, at least twice as many each time, up to the budget. The rows that go into a report need no page. The ledger's share of [one limit for all stores](#memory_total) is such a budget too, if it has room for five pages. A smaller share, or a size that the host sets for the ledger, is filled instead: each page allocates on first touch, by a new row too. Through the cap each row has its own slot. Beyond it, the global row ordinal selects a four-way set, replacing its least recently used slot. Crossing the cap clears cached rows but keeps the pages. Retirement or rewind releases the pages. Copies start cold; moves transfer the cache. | 360 B per slot (`kLedgerEntryBytes`: 216 B record, 16 B key and generation, 128 inline string bytes), 92,160 B per full page. The default takes 5,832 B for 729 pointers. With them it is 282,312 B while only the newest rows are read, 466,632 B during a walk over older ones, and never more than 67,098,312 B. An explicit 65,536-entry cap charges 23,595,008 B including 2,048 B for pointers. `cache_resident_bytes()` includes the fixed base, allocated directory and pages once, excluding allocator overhead, returned owning trades and separate materialized copies. | Inside a run up to 64 new rows wait in the window and go to their file together, so a row can be cached before it is written. A changed row is written first. A cold miss reads the requested descriptor and text. |
| Command journal | 2,048 events (`JournalStore::kMaxResident`, `src/native_order.cpp:1994`), in 32-event chunks (`kChunk`). Spilling stops when the incoming events fit or the resident count is at most 128 (`kKeepResident`, a stopping threshold rather than a floor) | Events own variable-size payloads. One journal prepared to spill also holds 163,880 B of transfer buffers: one 32,776 B write buffer and four 32,776 B reload buffers (`SpillStorage`, `src/native_order.cpp:2105`). The four decoded page slots hold the full values, including a large event's strings and opening lists | Each transfer holds up to 32,768 B of event data (`kSpillPageBytes`, `src/native_order.cpp:1999`) followed by an 8 B seal. A larger event gets one directory entry and spans as many transfers as needed. The final seal covers the directory record and all preceding page bytes. The journal verifies the whole page before decoding; for a spanning event it also checks each transfer again as it decodes |
| Order book | 4,096 rows | A row holds its request, so its size moves with the request's text and lists | The rows beyond the bound |
| Command-store resident prefix / read cache | Up to five 64 KiB payloads, each with at most 128 direct-mapped lines in `ReadThroughCache`. Default K is `5 * (65536 + 128 * (ReadThroughCache::line_bytes(512) - 512) + 2048)` bytes (`CachedScratchBacking::kCommandScratchMemoryBytes`, `src/command_scratch_cache.hpp`): the slab includes all shared tags, pins and replacement metadata; the 2 KiB allowance bounds each decorator's fixed control. For another representable build default C = `kCacheBytes`, the same bound is `K = 5 * (C + floor(C/512) * (ReadThroughCache::line_bytes(512) - 512) + 2048)`. The bound still counts five former stores: the sequence index, the dependency store, the index of sleeping orders, the trade store and the exit store. Pages larger than the selected payload (64 KiB by default) or smaller than 512 B bypass it | Independent of extent and bars. For internal payload capacity C and page size P, N = floor(C/P) and optional slab bytes are `C + N * (ReadThroughCache::line_bytes(P) - P)`; control bytes are separate. Capacities are `std::size_t` and page ids are 64-bit; no capacity-sized array enlarges the fixed object when the default is raised. Zero, sub-page or unrepresentable capacity bypasses. The host policy supplies independent inclusive allowances for the supported owners. Optional slab allocation failure selects direct backing I/O | Each disk store holds its prefix in the same slab until its extent exceeds the selected prefix capacity, then spills the prefix once and lends the slab to the shared read cache. Shared tags are constructed only after the entire prefix has landed. Failed spills retain the authoritative prefix for rollback and retry. Direct mode still charges logical extent against the same byte budget. Attached arenas retain direct mapped admission |
| Id-table read caches | The adapter no longer opens the four id tables. Their policy fields remain reserved. Standalone stores can still use `IdTableReadCache` with 4 KiB lines | The four reserved defaults total 192 KiB of payload. The adapter allocates none of it | Not applicable |
| Scratch files that request cache discards | 64 KiB of clean reads between discard requests (`ScratchFile::kCacheBytes`, `include/pineforge/detail/scratch_file.hpp:521`); writes use the configured batch size | On Linux the discard is advice to the operating system. It does not guarantee a limit on the pages in memory. The default map store does not request it | Not applicable |
| Report sink writer | the text form: a fixed 64 KiB buffer; a record line may not exceed 1 MiB. A [result file](@ref result_file): at most 1,179,648 bytes for the open blocks, their texts and the same buffer; a block has at most 4,096 rows | Counted in bytes | The sink file or stream |
| Cohort rosters (native working-request core, `cohorts_`) | 64 KiB for all rosters of a run together (`NativeWindows::order_cache_bytes`). A native program puts an order into a roster with `cohort_add`. The order stays there, also after its end, until `cohort_remove` takes it out. A cohort without a member takes nothing, and a converted script has no cohorts | 64 B for each cohort with a member, and 24 B (`RequestHandle`) for each place in its list, free places too | When the next member no longer fits, all rosters move into one table on scratch |
| Report artifact I/O windows (`run_json`, unjailed route) | The per-run 6 MiB default budget reserves the final report's 1 MiB window first, then equity/trade spools and open/close/event columns. Each declared series adds a 64 KiB window after those six fixed files; the sink reader has a separate 64 KiB page. Sizes are defaults, not refusals. | At most 6 MiB + 64 KiB × S + 64 KiB for S declared series, independent of bars, trades and report size. Series are unlimited by default; `--limit-output-series N` applies before creation and bounds S by N | Disk-backed temporary files; the windows are the resident part |

## Scratch bytes: the formula and a worked example {#memory_formula}

The scratch backing of a run is a sum of terms, one per store, each a count
multiplied by a bytes-per-entry figure:

```text
scratch bytes  =  base  +  sum over k of ( count_k x bytes_k )
```

`base` is the part that does not depend on the run's counts: the chunk and
page rounding. The counts
are the run's own: `S` script bars, `T` closed trades, `D` distinct ids, `L`
the longest id in bytes, `Q` distinct id pairs (`D x D` at most), `R`
successor-root rows and `E` stored equity points. The per-store figures below
are logical peak bytes before the arena's 1 MiB chunk rounding. They are
derived by hand in [the arena bound](../design/arena-bound.md), which also
gives the rounding and the command stores that this table leaves out.
No run of the corpus has checked that derivation.
The position-tail, cohort, entry-rank, erased minima and consumed-cycle terms
include the former adapter file, tables and their indexes. Version 2.0.0
removed those but kept the same allowances in the bound.

| Store | Logical peak bytes |
| --- | --- |
| Equity writer, when the curve is spilled | `24 x E` |
| Position tail | `(30 + L) x T` |
| Cohort id table | `(96 + L) x D + 1` |
| Entry-rank id table | `(60 + L) x min(D, 27) + 1` |
| Erased minima data | `(40 + L) x D + (40 + 2L) x Q` |
| Erased minima index | `1024` up to 32 keys, else `24 x slots(D + Q)` |
| Consumed partial-cycle data | `(41 + 2L) x Q` |
| Consumed partial-cycle index | `1024` up to 32 keys, else `24 x slots(Q)` |
| Ordered consumed-cycle fold | `136 x Q + 2088 x max(Q - 1, 0) + 2096 x savedPath` |
| Successor-root rows | `16 x R` |

Here `slots(k)` is the larger of 64 and the next power of two at or above
`2k`, and `savedPath` is `1 + min(Q - 1, 9 x (2L + 2))` for `Q > 0`.

Without the table slab, `16 x R` is the most. After the first 64 rows, orders
that are replaced again and again in the same sequence stand there once, with a
count. A run of a million bars that replaces the stop and the target of its
position on every bar, through some 23,000 positions, keeps about 1 MB of
rows; one row for each replaced order would be 32 MB.

**Worked example.** A run of `S = 100,000` script bars on a C or C++ host
that installs no report sink (the same figures hold for the jailed Python
profile without `--report-sink-fd`; unjailed `docker/run_json.py` installs a
temporary path sink by default, so it is not this case), `T = 1,000` closed trades, `D = 10` distinct
ids of at most `L = 16` bytes (so `Q = 100`), and `R = 2 x S = 200,000`
successor rows:

| Term | Bytes |
| --- | ---: |
| Position tail, `46 x 1,000` | 46,000 |
| Cohort id table, `112 x 10 + 1` | 1,121 |
| Entry-rank id table, `76 x 10 + 1` | 761 |
| Erased minima data, `56 x 10 + 72 x 100` | 7,760 |
| Erased minima index, `24 x 256` | 6,144 |
| Consumed partial-cycle data, `73 x 100` | 7,300 |
| Consumed partial-cycle index, `24 x 256` | 6,144 |
| Ordered fold, `13,600 + 206,712 + 209,600` | 429,912 |
| Successor-root rows, `16 x 200,000` | 3,200,000 |
| **Listed stores, logical peak** | **3,705,142** |

The equity curve is not in this sum: with no sink it stays on the heap, at
`24 x 100,000 = 2,400,000` bytes plus the vector's spare capacity. The trade
ledger window adds a fixed `13,824 + 13,824 = 27,648` bytes of heap, and the
spilled rows add `216 x 1,000 = 216,000` bytes of scratch plus their text.
These are hand-derived logical peaks, not an allocation or RSS measurement,
and they exclude the engine's own objects, the strategy's containers and the
input bars.

**The table slab.** The `bounded_memory` backend reserves the successor-root
rows in a slab prepared before the run. Its size, for a finite
batch of `S` input bars under the default manifest, is:

```text
slab bytes = 4096 x max( 1, ceil( 32 x S / 4096 ) )
```

For `S = 100,000` the slab is `4096 x 782 = 3,203,072` bytes. The former id
tables have no room there any more.
The jailed profile charges this slab and the inherited arena together;
[Scratch tables](@ref scratch_tables) has the full table.

## Fill history and numeric trade output {#memory_trade_windows}

Before a run, a C++ host can pass a `TradeCachePolicy` from
`pineforge/cache_policy.hpp` to `BacktestEngine::set_trade_cache_policy`.
The engine copies the policy and freezes it at admission. Use
`trade_cache_policy_for_run()` to read that copy. Each field is a
`CacheCapacity` in bytes. The three limits are independent of the decoded
ledger cache and of the C cache descriptor.

See [default budgets](#memory_defaults). Each index fits `floor(bytes / 16)`
cells. A standalone index reuses up to 64 cells for reads of earlier keys.
The report transfers `max(1, floor(bytes / sizeof(TradeC)))` rows per batch.

An index below one cell uses direct scratch access. The report needs at
least one row to transfer. Old fills and tickets remain readable. Disk
space for each index follows the highest spilled key, including gaps.
The scratch directory, arena, quota and write batch settings apply.

With a sink the closed rows go to the sink. For a FULL array above the
limit the writer sends batches to scratch, then returns a contiguous,
writable file mapping. Engine scans discard completed batches. Allow for
page rounding at both ends, fixed control storage, and a source and a
destination window when copying a stored report.
The full array still uses virtual address space. A caller or custom
presentation hook scanning it can fault pages back into RAM. Use a sink to
avoid that array for closed trades. Free each report with `free_report`
before detaching its scratch arena.

## Order storage

For a standalone order machine, pass `CacheDefaults` to
`set_order_cache_policy` before the first order. Each [pool setting](#memory_defaults) is a
byte allowance, independent of the number of bars. Zero uses scratch
directly. The prefix of each pool includes table slots, row descriptors,
and any text stored there. A row can straddle the end of the prefix.
Tables in one pool share its allowance, including both sides of a merge.

Standalone pools reserve up to 4 KiB of their allowance for a read line.
During an engine run the pools share the run's scratch cache instead.
An edit updates any overlapping bytes.

Use `order_cache_usage()` to see the allocated prefix and whether each
machine pool has spilled. A prefix takes its memory piece by piece as it
fills. With these defaults the pool for orders can reach 107 MB
(`default_order_pool_bytes`), the one for the orders at a price 214 MB
(`default_match_pool_bytes`), and those for names and for output 64 KiB each.
Scratch space follows the records written, including superseded ranges. The
order pool gives those back. Once it has grown to twice what stood there the
last time and by its allowance more, 64 KiB at least, the next `start()` writes
the standing records anew. A saved state keeps the ranges that it reads. The selection and
settlement stages also need fixed control storage and the ledger's fixed
descriptor and payload windows. Allow separately for current decoded strings, live
orders, lots, covers and exits, account and physical lots, and callers
that request a vector of results. These allowances do not bound those
objects or total process memory.

### Order link windows

Before beginning a run, call `defaults.apply_link(engine, windows)` with
`CacheDefaults::LinkWindows windows`. This installs the ordinary cache policy
and the link allowances. Each is in bytes. The run freezes its settings at
admission. Zero bypasses the resident prefix or selects the exact scan.
Tables share an allowance unless the row names separate owners. When a
calculation starts, the pool of `order_window_bytes` gives superseded ranges
back by the rule of the order pool above. Names and comments that no order,
call, exit or lot uses any more give their rows and letters back too. That
waits for 64 new ones, for as many as there are orders, calls, exits and lots,
and for half as many as are kept. Two for each order, call, exit or lot that has
come since the last time don't count: they can still be in use.

| Field | Default | Contents |
| --- | --- | --- |
| `note_window_bytes` | 65,536 B | Half for note and text numbers, records and exact reverse indexes; the remainder for borrowed text and quantity wishes. A larger byte sequence moves to scratch. |
| `order_window_bytes` | 2,048 B per calculation | Accepted definitions, replacement indexes, cancellation queue, waiting children and delayed activations. Delivery reads one leg at a time. |
| `settlement_window_bytes` | 65,536 B | The cuts that the account has booked, until each is a row of the trade list, and the position behind each fill. The next ones take the same room. |
| `input_window_bytes` | 65,536 B | Immutable input names, values and their lexical ordering, including sort workspace. |
| `fx_window_bytes` | 65,536 B | Staged rate timestamps and values, in supplied order. |
| `intent_window_bytes` | 65,536 B | Ordered hash input for the last selected pre-roll evaluation. Longer statements spill to scratch. Encoding uses a 1 KiB buffer and replay uses 4 KiB. |
| `partition_cache_bytes` | 262,144 B | N-day plans, their directory and room for lazy generators. The least recently used plan leaves first. An oversized plan serves only its current call. |

The link keeps the rows of the trade list in memory, 32 bytes for each open
lot, and the memory plan counts them. `opening_pages` controls the lookup of a
lot by its ticket.

For a frozen `BindOpenings` pass
both `openings` and `external_openings.get()` to `native_order::opening_count`
and `native_order::opening_at`. Rebuild callers that pass `LinkWindows`.

The live-ID admission set holds at most the configured `live_order_ids_limit`
names. Zero disables the check and builds no set. A borrowed standing order's
strings and wish remain valid until the next book change or the start of the
next calculation. Spilled views use
file mappings; their virtual extent and the pages a reader faults in can
grow. Charge scratch backing, current decoded payloads, fixed transfer buffers,
caller-owned results and process RSS separately.

Migration: existing `StagedConfiguration` callers may still supply owning
values. The adapter captures a private snapshot; the overload accepting
`windows` selects its limits. `staged_cache_bytes()` reports the two allocated
prefixes (inputs, FX). To read the standing orders use `visit_fixture_pending`
on the adapter. Return false to stop.

### Migrating order and trade readers

Rebuild C++ callers that use `CacheDefaults`, the desk or the account.
Keep the result of `done()` only while the lot is live. Copy a sender
or a spent key if it must survive another order.

Drain `Account::closed()` at each settlement, or supply a cut receiver
to `booked()` to consume each cut directly. For deferred collection the
account spools cuts in order. Pass `storage::make_pool(policy.output_cache_bytes)`
as the third account argument to choose the spool's resident allowance.
The returned vector belongs to the caller.

`CacheDefaults::materialized_cache_bytes` limits borrowed closed trade
copies to 64 KiB by default, separate from the decoded pages. The oldest
copy leaves first. A miss reads the row again from the ledger. Zero or a
row too large to cache uses just the current result. A borrowed row is valid
until the next ledger read. Use `TradeLedger::read()` for an owning row.

The C closed trade text functions lend immutable strings until the next
run or handle destruction. Later reads, even of the same field, do not
overwrite them. A separate first extent can use up to
`materialized_cache_bytes` (64 KiB by default); larger and subsequent
extents use scratch. The C native and Pine readers transfer closed text
in chunks of at most 64 KiB, applying the host's own display rules.
Result release prevents further reads; already published text remains
until the next run. C++ hosts with custom display logic can install a
`TradeLedger::TextProjection` callback with `set_text_projection` for
prefix/slice formatting, or keep their owning presentation.

### Migrating native readers and inputs

* `configure_native(spec)` still copies its input. To share a large input
  use `configure_native_shared(std::shared_ptr<NativeRunSpec>)`. Give the
  engine exclusive write access until replacement or destruction. It
  normalizes the input in place and can replace subscriptions and auxiliary
  data at begin. Do not resubmit the same live object for a second run.
* `native_visit_events` merges retained command, driver and account rows in
  `native_events` order. Stop by returning false. For one record's variable
  fields use `WorkingRequestCore::visit_journal_payload` or the free
  `native_order::visit_journal_payload` for a codec source. Text comes in
  slices and each list item is delivered separately. The core uses
  `event_payload_bytes` unless given an explicit byte limit. Do not mutate
  or reenter the journal from the callback. Owning decodes and the old
  reference getters still require a complete decoded value.
* `history().visit` and `live().visit` borrow one row per callback.
  Use `visit_native_working_requests` and `visit_native_open_lots` for
  streaming queries. C count/get functions keep a snapshot until the next
  count of that kind. A caller requesting a vector still owns that vector.
* To avoid a profit vector, implement `NativePrecommitRows` as a second
  base of a native host or call `visit_current_execution_profits`. Only
  the callback owns access to the span; the corresponding vector is empty.
  The C callback receives the same contiguous doubles. Legacy precommit
  callbacks still receive all rows, but oversize storage is released at
  the end of the attempt.
* `BindOpenings::from_incarnations` copies IDs in submission order to the
  existing opening store. Admission shares its frozen range with the close.
  C request owners and direct C++ vector inputs keep their vector form.
* Specialize `native_toolkit::OrderKeyCodec<Key>` with `enabled = true`
  and `encode(const Key&)` returning bytes convertible to `std::string_view`.
  Equal encodings must mean exactly equivalent ordered keys, including NULs.
  `OrderBook<Key>` then stores entries and key bytes together under the
  engine's `order_cache_bytes` at first insertion (64 KiB by default).
  A terminal handle stays known until cancelled, replaced or forgotten.
  Without the trait the book still uses the host's ordered keys in memory.
  `SessionKey::from_host(key)` additionally requires `encode` to return a
  stable `const std::string&`. Keep it immutable at the same address until
  **all** handles, archives, snapshots and other copies expire. Ordinary
  constructors still intern names. `visit_encoding(output_cache_bytes, write)`
  streams the binary length and text, using one byte at zero.

Contiguous scratch arrays use the same mapping as numeric report rows.
The allowances above bound their allocated heap payload, not the virtual
extent, disk space, mapped pages a reader faults in, or a jailed arena's
memory. For staging, the new and active feed tables can coexist until
configuration commits. While replacing a query snapshot or restaging a
table, allow for both the old and new versions.

## Default budgets and what they cost {#memory_defaults}

Hosts may optionally choose resident cache sizes per supported type with
`strategy_set_cache_policy_v1`. Defaults are internal. These sizes affect speed
and resident cache bytes only; all retained data remain readable from backing
on a miss. They do not limit logical records or backing extent. A run may read
scratch backing inside its bar loop at any setting.

The caller owns the `pf_cache_policy_v1` descriptor and its entry array. Set
`struct_size = sizeof(pf_cache_policy_v1)`, `version = 1`, and zero both
descriptor reserved words and every entry's reserved word. Supply
`entry_count` entries of `{kind, reserved, capacity_bytes}`. The engine copies their
values during the setter call and retains neither pointer. Each replacement
starts from defaults, so an omitted kind does not retain a previous override.
A null descriptor restores all defaults. Duplicate kinds, unknown kinds,
malformed descriptors and unrepresentable sizes fail atomically with typed
`setting_rejected`; nonzero reserved words use
`{"input":"cache_policy","reason":"unparseable_value"}`. Zero capacity is a
valid bypass setting for individual stores. Cache kind zero
is reserved and rejected as unknown. The `PF_CACHE_KIND_` values in
`pineforge.h` are 1 through 19 for stores and 32 for the total. Values 20
through 31 are unknown. A kind whose cache a later release deletes remains
accepted as a documented retired no-op; it never becomes an unknown-kind error.
Kinds 2 through 11 and kind 19 keep their numbers and defaults. The engine no
longer uses these eleven caches.

Every capacity is in bytes. `PF_CACHE_KIND_LEDGER_CACHE` (value 1) includes
decoded entries and the private page directory. It selects the largest row
count R satisfying
`R * TradeLedger::kLedgerEntryBytes + ceil(R / 256) * sizeof(void*) <= capacity_bytes`.
The entry width is 360 bytes and each page pointer is 8 bytes on LP64.
Both host and standalone byte settings use `TradeLedger::cache_rows_for_capacity`
(`include/pineforge/trade_ledger.hpp:90`). Explicit zero selects the engine's existing
zero-row bypass minimum. A nonzero setting below one decoded entry plus one
page pointer fails with
`setting_rejected` and
`{"input":"cache_policy","reason":"value_below_minimum"}`.
The existing 1,048,576-row ceiling is unchanged; a capacity converting above
it fails with reason `value_above_maximum` and the same input. A remainder is
unused, with no clamping. Allocated pointers and pages are reported once
in cache resident bytes; the fixed ledger/State base is separate. All other kinds include their
optional line metadata; a capacity below one line bypasses those caches.

Ordinary C alignment applies. The entry fields have widths 32, 32 and 64 bits.
The descriptor fields are `struct_size` (32 bits), `version` (32 bits),
`entry_count` (64 bits), `entries` (pointer), then `reserved[2]` (32 bits each).
On LP64 the entry is 16 bytes with offsets 0/4/8; the descriptor is 32 bytes
with offsets 0/4/8/16/24. Both align to 8 bytes.

Set the policy before admission, before the run's first store begin or append.
Begin callbacks, an executing batch and an active stream cannot change it.
Between completed runs, a new setting applies to the next run, including its
warmup, without resizing the preceding run's retained stores or borrowed views.
The hosts translate the [memory limit](#memory_total) into this same descriptor.

Unqualified names belong to `CacheDefaults`. `L(w,n)` means the byte
allowance for `n` complete lines of `w` payload bytes **including** the
per-line metadata (`CacheDefaults::lines(w,n)`). `P` is the platform page
size. These are per-owner defaults when the total is omitted. With a total,
owners of a setting share its allowance. Transfer sizes stay independent.

| Parameter | Default | Unit | What it pays for and why |
| --- | ---: | --- | --- |
| `ledger_rows` | automatic | bytes | Use the ledger byte budget unless the host explicitly selects decoded rows. |
| `ledger_cache_max_bytes` | 64 MiB | bytes | The most that rows of closed trades can take once somebody has read one, including page pointers. At the default, or at the ledger's share of [one limit for all stores](#memory_total), a run begins with about 0.3 MB and takes more when readers come back to older rows. Any other number is filled as rows are read and booked. |
| `materialized_cache_bytes` | 64 KiB | bytes | Reuse borrowed rows and their strings; evict the oldest copy first. |
| `trade_pages` | L(512,128) | bytes | Preserve retired kind 2 for old descriptors. |
| `dependency_pages` | L(512,128) | bytes | Preserve retired kind 3 for old descriptors. |
| `exit_pages` | L(P,⌊65536/P⌋) | bytes | Preserve retired kind 4 for old descriptors. |
| `book_pages` | L(512,128) | bytes | Preserve retired kind 5 for old descriptors. |
| `retained_sequence_pages` | L(512,128) | bytes | Preserve retired kind 6 for old descriptors. |
| `cohort_id_pages` | L(4096,16) | bytes | Preserve retired kind 7. |
| `exit_rank_pages` | L(4096,16) | bytes | Preserve retired kind 8. |
| `erased_minima_pages` | L(4096,8) | bytes | Preserve retired kind 9. |
| `consumed_cycle_pages` | L(4096,8) | bytes | Preserve retired kind 10. |
| `position_tail_pages` | L(4096,16) | bytes | Preserve retired kind 11. |
| `successor_root_pages` | L(16,64) | bytes | Hold 64 committed successor records for root lookups. |
| `receipt_tail_pages` | L(32,64) | bytes | Hold 64 committed group receipts for scans. |
| `chain_segment_pages` | L(24,16) | bytes | Reuse 16 committed chain directory records. |
| `equity_curve_pages` | L(24,2730) | bytes | Keep complete equity points within 64 KiB of payload; sequential reads use a separate fixed block. |
| `ta_history_pages` | `default_history_bytes` | bytes | Keep short Series, numeric rings, HeldHistory and indicator windows resident and page long histories without reducing lookback. |
| `feed_calendar_pages` | 256 KiB | bytes | Reuse whole pages of each trade-day, week or month column. |
| `recorded_series_pages` | 256 KiB | bytes | Cache each recorded request tape unless its setter supplies a capacity. |
| `projection_exit_pages` | L(512,128) | bytes | Preserve retired kind 19 for old descriptors. |
| `order_cache_bytes` | `default_order_pool_bytes` | bytes | Share the projected book, group index, leg ranges, prices, labels and tickets. |
| `name_cache_bytes` | 64 KiB | bytes | Keep first appearances, name nodes and reverse lookups together. |
| `match_cache_bytes` | `default_match_pool_bytes` | bytes | Share candidate queues, ranks, membership, cuts and prices. |
| `output_cache_bytes` | 64 KiB | bytes | Buffer fills, the outcome tail, deferred account cuts and each borrowed profit span. |
| `lot_cache_bytes` | 64 KiB | bytes | Bound the selection pool and staged trade ledger cache separately per settlement, with a separate allowance shared by the places, the quantities and the rows of the lots that a fill cuts. |
| `TradeCachePolicy::fill_bar_pages` | 64 KiB | bytes | Hold 4,096 chart time cells before spilling. |
| `TradeCachePolicy::opening_pages` | 64 KiB | bytes | Hold 4,096 ticket cells before spilling. |
| `TradeCachePolicy::report_trade_pages` | 224 B per calculation | bytes | Batch complete numeric trade rows on the FULL route. |
| `NativeWindows::event_cache_bytes` | 64 MiB | bytes | Buffer drivers, accounts, callbacks and journal chunks independently. |
| `NativeWindows::match_cache_bytes` | 64 KiB | bytes | Bound each list of orders that a price has reached, that have ended, or that a cancel names. |
| `NativeWindows::order_cache_bytes` | 64 KiB | bytes | Buffer book indexes and transfers. |
| `NativeWindows::subscription_cache_bytes` | 64 KiB | bytes | Bound each series, feed name, bucket and range sequence. |
| `NativeWindows::calendar_cache_bytes` | 64 KiB | bytes | Share span certificates across four days; fall back to exact calendar lookup. |
| `NativeWindows::diagnostic_cache_bytes` | 64 KiB | bytes | Index warning objects without copying their text into the index. A second window of this size holds the coverage rows of a run on every history tick. |
| `NativeWindows::feed_cache_bytes` | 64 KiB | bytes | Share the allowance per table of staged feed descriptors and pointer slots. Oversize arrays use scratch; the host still owns the bars. |
| `NativeWindows::event_payload_bytes` | 4,096 B | bytes | Journal payload visitor and optional codec preload per event. Text transfers use at most 4,096 B, one byte at zero, plus the existing page workspace. Zero disables preload. |
| `NativeWindows::tick_chunk_bytes` | 64 KiB | bytes | C trade tick conversion. Preflight covers the whole batch. The converted prefix goes to scratch before the first callback. |
| `NativeWindows::snapshot_window_bytes` | 64 KiB | bytes | Per index for C working and marked lot snapshots. Replacement temporarily keeps both indexes. Text is written to scratch and mapped for the lifetime of the snapshot. |
| `NativeWindows::output_chunk_bytes` | 64 KiB | bytes | Calculation plan points. A refused plan publishes no points. |
| `NativeWindows::site_window_bytes` | 64 KiB | bytes | Native feed labels across all site slices in a preparation. |
| `NativeWindows::request_window_bytes` | 64 KiB | bytes | Foreign subscription ordinals per host. |
| `NativeWindows::feed_window_bytes` | 64 KiB | bytes | Borrowed instrument slots, taken at first installation. The consumer still owns a contiguous table of the descriptors and pointers. |
| `NativeWindows::calendar_window_bytes` | 64 KiB | bytes | Pending calendar metadata, separately for opening and closing indices, taken at first insert. At this default they stay in memory whole until the run begins. With a [limit for all stores](#memory_total) the run then takes them into their share. The installed calendar is an owning array. |
| `NativeWindows::delivery_window_bytes` | 64 KiB | bytes | Nested deliveries, at least the active frame. A scratch mapping holds older frames for nonthrowing pops. |
| `WindowCacheCapacity::pages` | ⌊`default_history_bytes` / L(8192,1)⌋ | pages | Give standalone numeric windows the same allowance as run-created ones. |
| `TailWindowConfig::successor_root_rows` | 64 | rows | Size standalone successor batches and their read cache. |
| `TailWindowConfig::receipt_rows` | 64 | rows | Size standalone receipt batches and their read cache. |
| `TailWindowConfig::chain_segment_rows` | 16 | rows | Size standalone chain index batches and their read cache. |
| `RuntimeHistoryOptions::runtimeHistoryResidentBytes` | 64 MiB | bytes | Keep short live replay inputs resident, then spool accepted bars. |
| `PF_SCRATCH_WINDOW_BYTES` | 32 MiB | bytes | Bound simultaneous arena mappings, independently of backing size. |
| `detail::o1::Shape::resident_pages` | 64 | pages | Fix the object store workspace at open; 4 KiB pages by default. |
| `detail::o1::Shape::plain_bytes` | 0; 256 MiB in the default script store of a run. With a memory limit a page of 4 KiB for each 8 KiB of the script's share, less the 64 pages above: 2.3 MiB with `--process-memory-limit auto` | bytes | Keep the objects of the store on the heap up to this size, with 16 bytes for each block. What was used least recently goes to the backing first. Below 64 KiB nothing stays on the heap. |
| `detail::o1::Shape::plain_apart` | false; true in the default script store of a run with a memory limit | flag | Set `plain_bytes` aside for this store as a part of its workspace. A block then counts with what the allocator adds to it instead of 16 bytes. Without the flag, waiting orders, open lots and exits share `plain_bytes`. |

Defaults given as a name or per calculation come from `cache_policy.hpp`. They
hold the working set of `default_order_calculations` calculations, with one
quarter on top. A longer run writes to scratch and gives the same results.

An engine run shares **one scratch cache** between its history stores. The
default is `default_spill_bytes`, and 4 MiB (`streamed_spill_bytes`) in a run
that streams its report, as `pineforge-run` and `run_json` do. A page is taken
when a file first needs it, and a total for the stores can only lower both
sizes. Without such a total, a run that returns its report begins with 256 KiB
(`first_spill_bytes`). It goes up to the default when it has read one of its
stores back more than eight times over, or when it can't write its file.
Before the first spill its pages hold
the original bytes. When they fill, the engine writes them to one unlinked
file. Each store has its own logical offsets. The file reuses space released
by other stores. A read miss fetches a page or the remaining part of the
last page and replaces the least recently used page. Closing a run does
not invalidate a mapped report still owned by its caller. Temporary writes
need no durability sync. The final sync of the published report is separate.

Standalone windows can use the entire `default_history_bytes`. From its first
write a numeric window of up to 1,024 values lies in one block with a head of
16 bytes. The in-memory representation of a longer one reserves 256 bytes per
page for ownership metadata. The same
shared cache serves spilled numeric windows. Even a longer window starts with
space for the first and last pages: a few thousand sequential appends or
newest-first pushes need no numeric scratch. The first write outside these
edges copies them to backing and initializes the gaps. Misses read up to
1,024 values, including a short last page. Cache eviction does not retire
a sample. The requested history length still determines which offsets are
valid. An explicit `SIZE_MAX` byte setting or `WindowCacheCapacity::kKeepResident`
keeps the owning representation. Zero bypasses read caching.

Count each numeric Series, ring, held history, extrema column, WMA and
live snapshot separately. The transfer page and fixed owner controls are
separate. Nonnumeric handles retain their object ownership. This budget
does not prevent other stores, including the ledger, from writing scratch
on a short run.

The run converts `ta_history_pages` from bytes to complete 1,024-double
lines including cache metadata. `WindowCacheCapacity` takes a page count
directly. Rebuild C++ callers and set an explicit allowance before
construction if a larger window should stay resident.

The allowance applies per window. Call extrema split it between values and
bar indices. Median, Mode, VWMA, ALMA, RCI, mean deviation, CCI, center of
gravity, correlation, standard deviation and percentiles
divide it between their arrays in declaration order, with earlier arrays
taking any remainder. For correlation the first coordinate comes first;
for standard deviation the numbers come before their squares;
for percentiles the call history comes before the ordered ranks; for mean
deviation, CCI and center of gravity the last numbers come before the last
bars, a window that is only there while the two differ. Pivots, moving sums,
simple-average EMA seeds, WMA, variance, change, momentum, rate of change,
the flow rings, linear regression, percent rank and
positional lags use the same policy. Count each replay history separately
from the fixed window rebuilt when the requested length changes, and the
bars of such a history once more after a bar skipped the call.
Growing a ring can select scratch early to fit the old and new data together.
Count each live checkpoint separately: a copy can share immutable backing
but has its own read allowance. Fixed owner state and a transfer buffer of
at most 8,192 bytes per operation are separate from optional cache lines.

`ta::PercentileWindow::push_paged` and `repush_paged` return a borrowed
view, empty during warmup. Read it by index or call `nearest_rank` or
`linear_interpolation` before the next update. These reads need no full
vector.

Fixed records use at most 1,024 values per line, fewer for records wider
than a double. String windows count slot storage and string capacity. If a
slot outgrows its share, the offsets, lengths and bytes go to scratch; the
owning lookup result still needs space for that string.

For a native host's own opaque element type `T`, the default remains owning.
Without a specialization the host must bound its history slots, nested
allocations and copies. To opt in, include `pineforge/element_serialization.hpp`
and define `pineforge::ElementSerialization<T>` before the first use of the
collection, consistently in every translation unit. Rebuild those callers.
Set `static constexpr bool enabled = true` and supply two static functions:

* `template<class Output> static void write(const T& value, Output& out)`
  emits the fields in order with `out.write(address, byte_count)`.
* `template<class Input> static T read(Input& in)` reconstructs one value
  with `in.read(address, byte_count)`. `in.remaining()` gives the unread byte
  count. The reader must consume the entire record, including embedded zeros.

For nested fields, pair `out.element(field)` with `in.template element<U>()`
in the same order. Each field has its own length. Strings, numeric vectors,
vectors of strings, and nested vectors use the same trait recursively.
Numeric vectors transfer as one range; short fields share a 4 KiB read buffer.
For a record containing graph references set `static constexpr bool
contains_handles = true` in its specialization. Vectors infer this from
their element type. A reference field stores its edge position in the
record; the graph holds the actual binding and traces it during collection.
An array that hashes a new host type needs its specialization's
`hash(const T&, Sink&)` to fold the canonical logical value.

Use a self-contained representation that reproduces every observable field.
The streams are borrowed for the call. The host bounds its codec's temporary
memory and the owning result. A specialized host history keeps the directory
and records on scratch even when the slot count is small: a single value can
exceed the allowance. Resizing and copying a checkpoint transfer encoded
bytes in fixed blocks. The encoded size is not a lookback limit.

References to mutable objects need identity, not a value encoding. For
graph-backed elements the run owns one object store and its graph through
the last user of either. History holds a rooted table of child IDs and no
second payload cache. A checkpoint copies the table, so reassigning a slot
does not retarget the checkpoint, but mutating the child is visible to both.
Charge the store's resident workspace once, including its mandatory minimum
at tiny settings. A borrowed ID must remain reachable at collection points.
Use `detail::SharedElement<T>` for an owning alias to a serialized object.
`make(store, value)` creates an identity, `read()` returns a value, and
`write(value)` updates that identity for every alias. Replacing a collection
slot only changes that binding. Plain serialized values retain value semantics.
Rebuild C++ users of `UdtGraph` with these headers. The graph tracks live
native pins without writing a new durable root on a lookup.

Bind one `detail::ElementStore` to the run's existing graph. Use
`ElementStore::shape(allowance)` when opening its underlying store, and keep
`ElementStore::Scope` active during construction, use and destruction of
the run's collections, including arrays of opted-in elements. The store
and graph must outlive every owner. Populate `ElementSlots<T>` for a
collection plane; its edges, Series bindings and array cells refer to the
same graph. A shared range of 256 IDs serves adjacent slot reads. Edits to
that table, rollback and collection invalidate the range. Collection runs
at the graph owner's existing safe points.

`charged_bytes()` includes the store's reported workspace, the shared range
and live mandatory charges. `publish_to` sends the absolute total to one
script-budget pin; its callback context must outlive the charges or be
detached first. Count owning fallback slot vectors, Series directories and
shared pages, escaped native owners, and borrowed row images for their
actual lifetimes. Keep a separate `ElementPin` for a raw row until release;
refresh its charge after edits. An owning result returned to a host remains
the host's responsibility. A mandatory pin may put the total over budget;
the byte allowance does not reject a count or trim a value.

For opaque types without a codec, provide `observe_owned_storage(OwnedStorage&) const`
to count nested allocations as well as the enclosing slots. If the host gives
no way to measure those allocations, the account reports `UINT64_MAX` until
the last incomplete charge is released. This consumes all optional headroom;
it is not a measured byte count. The host must bound these owning values and
their aliases. A shared pointer alone does not make its referent spillable.

Native runs also use the byte allowances above from `CacheDefaults::NativeWindows`.
Set them before admission with `defaults.apply_native(engine, windows)`.
This installs the ordinary policy and the native windows together. The
native settings persist until replaced and each run takes its own copy.
They are C++ settings; the numbered C cache kinds above do not select them.
Each allowance applies separately to each sequence in its row. For a record
of width `w`, the tail holds `floor(bytes / w)` complete records. A standalone
sequence takes the part that it keeps for reading (see below) off the bytes
first. When the result is zero, a writer still needs one transfer record. File
extents and the logical number of records can grow independently of the windows.

Standalone native row sequences reserve 4 KiB of allowances of 8 KiB or more
for reading consecutive spilled records. Runs use the shared cache instead.
The journal takes whole chunks of 32
events, at least one and at most 64 chunks, plus a partial edge and one
spare. Event payloads are separate. Candidate reuse charges two slots per
candidate for vector growth and resumes full scans when the cache fills.
Allow separately for one active series while reading
its spilled state and fixed book transfers of 1 to 4,096 bytes. Complete
warning objects live separately. Each published array is a borrowed mapping.

Each warning array remains readable through the run even after another
warning is added. The mappings consume address space; a reader can fault
their pages back in. An attached arena retains the corresponding regions
until release. These allowances do not cap caller-owned vectors, the
host's specification, decoded strings or the total process resident size.

Rebuild the engine and its C++ callers together. Set these windows through
`apply_native` **before** installing feeds or calendar metadata. C callers
use the defaults. `BacktestEngine::stream_push_c_ticks` accepts the same
array as the C batch function. For paired FX arrays, pass the timestamps,
rates and count to `NativeStrategyHost::configure_native_fx_pairs`. Validation
borrows the arrays only for the call; the installed curve and the original
`NativeFxCurve` interface still own their values. `StoredOpeningRange` retains
one opening and spills subsequent handles. Budget space for both old and new
snapshots during replacement. Scratch-backed snapshot strings can fault mapped
pages back into memory when read; their virtual extent and the arena charge
are separate from the row windows.

Include `pineforge/runtime_children.hpp` and iterate
`runtime_children(bar, subdivision)` to consume children in order. Copy a
child before advancing if it must outlive the iterator. Instrument feeds
move into the run specification together with their columns. A 64 KiB
scratch sequence retains the names for the restore check; restoring the
owning directory may coexist with the preceding specification.

The following fixed settings are in `CacheDefaults`:

* `record_window_bytes` is 64 KiB for a decoded CSV field. Longer fields
  spill. Numeric conversion uses at most 1,100 significant digits plus a
  nonzero-tail digit, sign, decimal point and exponent.
* `calendar_text_bytes` is 64 KiB across four feed clocks, split between
  session, zone and database root, and independently 64 KiB across eight
  wall-minute zone keys. Both leave room for string growth. Longer
  keys use the uncached path. Parsed window tokens use the 64 KiB default
  of `NativeWindows::calendar_window_bytes`.
* `calendar_context_bytes` is 64 KiB of day records and owned spans per
  interval context. Larger queries recompute values. This does not bound
  the number of borrowed calendar contexts or their literal text.
* `calendar_span_limit` is 720 spans per civil day. Each span and each
  separating break occupies at least one of 1,440 minutes. A memo has
  64 day slots and one scratch day. Dense declarations use a fixed array
  of 1,440 end minutes before resolving instants.
* `calendar_argument_bytes` is 64 KiB per argument cache entry (up to 32
  per thread). One quarter holds argument ranges. Each of 64 days gets
  256 bytes each for two interval lists and one occurrence list. Older
  records spill; the entry's session and zone strings are separate.
  Beside these entries a thread keeps its last 16 questions of `time()`
  and `time_close()` about session hours, in 3,208 bytes: the texts of
  each, up to 106 characters, and the time in which its answer holds.

Allowances include the ledger's private entries and page directory or other
caches' optional line payload, tags and replacement/pin metadata;
fixed control state and mandatory transfer/transaction workspaces are
accounted separately.
An explicit capacity on either C++ recorded-tape setter takes precedence
over `recorded_series_pages`, including zero or the internal-default value.
Omitting the capacity selects the admitted run policy at each preparation;
replacing the tape without a capacity restores that inheritance. See
[Feed projection readers](../feed-projections.md).

**Recorded series ownership.** A Pine host keeps one immutable tape per
installed name, even when the tape is empty. Installation is an idle-host
operation. Finishing a run does not discard names. A successful replacement
releases the previous reader and its cached pages; a rejected replacement
leaves the prior tape installed. Destruction releases the registry. Allow
room for both providers while validating a replacement.

The shared resident-byte total includes the registry's allocated map nodes,
external key strings, allocation ledger, built-in providers and their control
blocks, scratch metadata and allocated projection lines including tags.
The per-tape page setting does not limit the number or length of names.
Budget all simultaneously installed names. Scratch file extents and the
transfer page used during a read are separate.

For a host-supplied reader the engine owns a shared reference, but cannot
measure the reader's private buffers. Existing setters count the reference
and projection; the host must budget its provider separately. To include
that storage in the same total, rebuild and call
`set_recorded_series_reader_with_bytes(key, reader, reader_bytes, cache_capacity_bytes)`.
Supply the reader's exclusive resident bytes, including its control block
and any retained input arrays. For a shared provider, assign its bytes only
once across the live names and update the charge when ownership changes.
Keep the data immutable and the declaration valid until replacement or
host destruction. Omitting the final argument inherits the run's page
policy. The declared charge is physical accounting only.

In particular, host tail allowances size committed-row read caches only;
they do not also resize the 64/64/16-row pending write batches.
The default line counts preserve the existing payload capacities. Optional
cache allocation failure bypasses. For the ledger's private directory and
pages, failure disables further cache allocation for that ledger (for an
explicit row setting until `clear()`; for the byte default until the retained
population has doubled since the failed attempt), while backing reads, appends
and replacements continue normally.
Real backing I/O, corruption, arena/slab
exhaustion and explicit output-materialization failures retain their typed
failures. Hosts cannot configure the size of the command journal's read cache.
Generic numeric scratch sequences, selected `SpillCurve` readers,
other TA buffers, opaque object Series and raw caller-owned feeds are outside
the supported kinds above.

Scratch-table manifest maxima and the command arena's 1/16 share remain
admission quantities, separate from cache policy. The defaults below let a
host add up the existing owners and workspaces; see
[Fixed resident bounds](#memory_fixed).

| Kind of store | Default budget | Resident memory at that budget |
| --- | --- | --- |
| Trade ledger | 64 descriptors and a payload tail, plus the default decoded cache with or without a report sink | 27,648 B for descriptors and tail in the fixed base. Allocated pages and directory on LP64: nothing until somebody reads a trade, then 282,312 B while only the newest rows are read, 466,632 B during a walk over older ones, and up to 67,098,312 B when readers come back to all of them; see [fixed resident bounds](#memory_fixed) |
| Command journal | Up to 2,048 resident events at the default; large publications cross the same spill boundary as individual commands | Not a constant per event; plus 163,880 B of transfer buffers per journal once it prepares to spill |

## Report and ID windows

The following are C++ settings in `CacheDefaults`. A byte allowance applies
to each named sequence, not to the whole process. For a fixed record of
width `w`, the native row writer keeps at most `max(1, floor(bytes / w))`
rows. The one transfer row is required even at zero. Copies share the
backing until an edit. Mapped arrays and NUL-terminated strings use address
space and scratch proportional to the published data. A reader can fault
pages back in; the windows are not an RSS limit. An attached scratch arena
is still charged separately.

| Store | Allowance and default |
| --- | --- |
| Series values, event ordinals, constants and their written bits, pending events, stream actions, trace entries, live trade staging, and each FULL diagnostic, trace or label pointer array | `output_cache_bytes`, 64 KiB per column or array. Set before the run. Event messages, action strings and spilled prefixes use scratch. |
| Trace label offsets, exact reverse lookup and short-name lookup | `name_cache_bytes`, 64 KiB per index. The short-name index takes at most one entry per 192 bytes and only labels up to 64 bytes. |
| Explicit C++ action and event reference getters | `borrowed_output_bytes`, 64 MiB per queue for nodes and text. Excess references stay pinned until mutation, clear or destruction. The C readers and the view readers bypass this cache. |
| Seeded terminal report rows | `set_trade_view_cache_bytes`, 64 KiB decoded ledger cache, in addition to fixed ledger workspace and one detached result. |
| ID pairs | `id_window_bytes`, 64 KiB for the explicit reference map before spill. |
| Process registries | `endpoint_slots`, 4096 distinct concurrent quota sockets; `replay_handle_limit`, 4096 simultaneous replay configurations. Excess registrations are charged until removal. A duplicate socket shares a slot; a copied replay shares its immutable configuration but has its own cursor. |
| Allocation observer | `accounting_window_bytes`, 64 KiB per walk or the argument to `OwnedStorage(bytes)`. Address and type identities spill together. The window then covers the read cache. `observer_workspace_bytes` includes the spill control object separately from the measured owner's allocations. |
| Coverage rows of a run on every history tick | `NativeWindows::diagnostic_cache_bytes`, 64 KiB: half for the rows, half for their observations. The row of the current bar stays in memory, the others use scratch: 120 bytes for a chart bar and 16 for each of its calculations. |

Pinned storage can grow past these targets. Include the excess in a host
memory estimate, along with the external string capacities (including
terminators) of live lots, settlement trades, failure arguments and both
retained error strings. Short strings stored inside their owners need no
additional charge. The engine's internal budget adds the shared live charge
once across simultaneous owners. This is separate from the per-run cache
statistics reported by `pf_report_cache_stats`. Exceeding a pin target
does not discard an event or reject a command.

Migration: use `stream_order_action_view` and `output_event_view` to scan
arbitrary indices. Copy text before the next mutation or clear. The latter
returns the message separately as a view, including embedded zero bytes.
`OpenReportRowSource::materialize` lends one row until the next row read;
use `row` for an owning copy. Free report arrays with `free_report`.
For large diagnostics use `visit_failure_json` or `visit_escaped_string`.
Consume each fragment during the callback. The JSON readers take a byte
allowance, clamped to 1–4096 bytes per transfer. `IdPairStore::visit_parts` uses
1–512 bytes per transfer, and an empty key has one empty fragment.
Owning projections (decoded events, escaped strings and legacy live patches)
still require space for their requested contents. `LiveReportAccumulator::visit_update` sends equity points, trades,
security rows, state hashes and names, each array in order, and leaves no rows in
the patch; publish them only if the call succeeds. The live runner takes its
first read this way.

## Script value windows {#memory_script_windows}

In C++, create a `ScriptCacheScope` on the thread that constructs the script
values. Without a scope the thread uses the same defaults. The scope copies
the policy; nested scopes restore the previous policy on exit. Matrix copies,
snapshots and structural replacements share their source's byte budget,
including the time that both the old and the new storage are live.
These settings do not enter the map's admission limit or the state hash.

```cpp
pineforge::ScriptCachePolicy policy;
policy.resident_bytes = 8 * 1024 * 1024;
pineforge::ScriptCacheScope windows(policy);
// Read windows.peak_charged_bytes() before exit to include pins and estimates.
```

| `ScriptCachePolicy` field | Default | What it sizes |
| --- | ---: | --- |
| `resident_bytes` | 67,108,864 bytes | Shared allowance for optional windows, including legacy drawing records and label payloads. |
| `string_chars` | 40,960 | Maximum characters per text transfer. The byte string API uses the same number as a stricter encoded byte limit. A chunk can split a UTF-8 sequence. |
| `matrix_cells` | 100,000 cells | One numeric or fixed-record generic matrix plane, including a replacement, checkpoint or copy. Also limits the numeric mode sort records. |
| `matrix_rows` | 100,000 indices | One row permutation. Flat matrices store both dimensions even at zero width, with no row array. |
| `array_elements` | 100,000 doubles | The real parts exported by the eigenvalue visitor. Row and column visitors need just one cell. |

A plane or permutation that does not fit its count or the remaining bytes
uses indexed `ScratchFile` transfers. Generic boolean cells take one byte.
String cells hold a fixed record, including up to 24 inline bytes; longer
text goes to an append-only scratch file. A copy can share immutable byte
ranges. Zero disables optional storage. A transfer still needs one record or
one byte. File extents, attached arena memory, fixed object headers and caller
allocations are separate from the counters.

**Migration.** Rebuild C++ code that uses matrices, drawings or their checkpoints.
Existing owning conversions still allocate their full results. To avoid
that allocation, replace `to_std_string()` with `visit_bytes(emit)` and
`map.get(key)` with `map.visit_value(key, emit)` (false for an absent key).
Use `map.visit_values(emit)` for live insertion order or `image.visit(emit)`
on a keys or values snapshot backed by the script store. Use
`visit_row(index, emit)` and `visit_col(index, emit)` for either matrix type.
These sequence callbacks receive `(index, value)`. A `std::string` arrives
as consecutive `std::string_view` pieces with the same index, including one
empty piece for an empty field. A single field callback takes just the value
or piece. `visit_eigenvalues(emit)` passes one double at a time. Consume each
borrow before returning from the callback and do not mutate the source.

The scope's `resident_bytes()` reports current charges. `peak_bytes()` is
the peak at optional admissions. `peak_charged_bytes()` includes mandatory
pins and estimates of dense workspace. These can exceed the allowance:
new optional allocations then bypass the cache. Neither peak measures RSS.
Opaque C++ cells and map handles can own additional objects.

The legacy drawing arena keeps up to its count plus six records before
spilling, linefills like the other kinds, or spills sooner under byte pressure.
The cap sizes the resident window only. A scratch index preserves issued
IDs, including deleted records, and a checkpoint shares its immutable
history. `spilled_records()` reports the logical records on that path.
Explicit slot arenas still reclaim deleted slots and can page their label
text separately. Prefer builtin getters when you only need a field.

A drawing that changes in the scratch file is written over in its place. Only
what a checkpoint still reads is left as it is, and copied for the change. When
more than half of the file is out of reach, the rest moves to a new file. So the
file holds at most twice what can be read from it, and 64 KiB more. While the
rest moves, both files stand.

`DrawingArena<LineRec> lines{StandingDrawings{}}` makes a legacy arena that
has no count and keeps only the drawings that stand. Its room does not grow
with the number of drawings a run has made, and it spills under byte pressure
alone. IDs, order and getters are those of the other arenas. Take it where no
code copies a deleted drawing (that call throws here) or asks a deleted
linefill for its lines (they are na here). `PINEFORGE_HAS_STANDING_DRAWINGS_V1`
says that the header has it.

| Borrow | How long the engine keeps the materialized storage |
| --- | --- |
| Map hash callbacks | One decoded string for the duration of each key or value callback. `put_all()` can also need the source key, source value and previous value together for one insertion. |
| `GenericMatrix::row_ref()` | The requested row belongs to the matrix. Repeated reads return the same vector. A structural replacement of the rows, reshape, restore or final destruction ends the borrow. |
| Both `NumericMatrix::data()` overloads | The full `MatrixXd` belongs to the matrix identity. Restore updates the same object. No release call exists; its last owner releases it. Host resizing is reflected in the charge on the next matrix access. |
| Drawing `at()` and `pf_require_live()` | Keep the returned holder while using `*` or `->`. In a declared-count arena, holders share one record per ID. The last holder releases a read-only record immediately. A writable record stays charged until the next non-const call saves it; a failed save throws from that call and leaves the record for retry. Holders survive deletion (`alive` becomes false) and moves. Replacement or destruction detaches them from the arena. Explicit slots still own their text until replacement or deletion; stale IDs use the immutable missing record or the discard destination until reset. `pf_label_get_text()` returns a caller-owned string. |

Dense operations can require full input images, output planes and Eigen
workspace even for a spilled matrix. Each decoded input is charged while
in use. Product, power, factorization and eigensolver operations also charge
a shape-based estimate for the duration of the call. These estimates do
not reject a shape or change the solver. A power needs the workspace of one
product: its squares are matrices of their own and can wait on scratch.
The eigenvalue export has its own optional window.

## Getting the bound before a run {#memory_before}

* The slab: evaluate the formula above, or call `default_scratch_manifest`
  with the number of bars (header `include/pineforge/detail/scratch_defaults.hpp`;
  the Python host mirrors it) and size the slab from the manifest. A host can
  also set its own maxima through `pf_scratch_tables_v1`.
* The arena: the host chooses `PF_SCRATCH_ARENA_BYTES`. The calculator
  `scripts/arena_bound.py` returns a certified byte count or marks the term
  `unbounded`. It certifies nothing for a general strategy in this release, because
  the compiler facts it needs are not produced yet, so a host starts from its
  default arena and may re-place the run on a larger one after `arena_exhausted`
  (a host that makes one attempt returns the failure instead).
* The whole program: `--memory-plan` prints [one number for it](#memory_plan)
  before the run starts. The formula and the constants above size the scratch
  backing alone.
* The engine's own part: another host can ask `strategy_memory_plan_v1` (header
  `include/pineforge/memory_plan.h`) after the settings and feeds are installed
  and before the run. The call changes nothing. The program, the chart rows and
  other rows that the caller owns are not counted.

`store_bytes` and the seven sizes below it add up to the engine's own memory.
`list_bytes` counts the arrays that the script keeps, each filled to [its end](#memory_script_ends),
or to 100,000 elements without an end. It is 0 when the compiled strategy does not state its arrays.

`chart_bar_text_bytes` and `chart_bar_row_bytes` are not a part of this memory.
They are for a run on every history tick, else 0. The first is the longest text
that one bar of the chart adds to the run's warnings. The second is what the
engine keeps in work files for this bar, its text included.

Three sizes more are for work files alone. `live_file_bytes` is the most that waiting
orders, open lots and their exits hold there at one moment, with up to `open_lots` lots
open. In it is also what [their lists](#memory_record_sizes) have beyond the part that
`position_bytes` and `order_bytes` count. `trade_name_bytes` is what the names of a closed
trade take beside its rows, and `trade_returned_bytes` what of these rows and names a run
with a report sink gives back.

`open_places` is 0 when no part of the run can go above its number. A bit names
a part that can:

| Bit | Part | The run goes above the number when |
| ---: | --- | --- |
| 1, 2 | `position_bytes` | more than 1,000 exits under names made at run time wait or stand on open lots |
| 4 | `fixed_bytes` | a session text made at run time has more than six windows |
| 8 | `script_bytes` | a pattern of `str.match` is longer than 1,024 characters |
| 16 | `position_bytes` | `strategy.order` has more than 1,000 lots open, or a native host without `max_open_lots` has any |
| 64 | `position_bytes`, `order_bytes` | an id or a comment is longer than 64 characters |
| 128 | `position_bytes`, `order_bytes` | more than 1,000 orders under names made at run time wait, or more than 1,000 orders of a native host |
| 256 | `list_bytes`, `script_bytes` | objects of the script's own types, or texts in a list, take room that is not counted, or a setting took [the end](#memory_script_ends) of the script's arrays or matrices away |
| 512 | none: a work file | the script calls `line.copy`, `box.copy` or `label.copy`, so the strategy keeps the removed drawings of that kind too. So does a strategy in C++ with a `DrawingArena` that has a count |

For a native program, bit 128 says that `max_unfilled_orders` has its default. Bits 1
and 2 are never set, because its trails are orders too. Bit 16 says that it has no
`max_open_lots`: `position_bytes` then counts no open lot. Bit 64 is always set.

## What each store grows with {#memory_scaling}

The last column says where the rows go that do not fit into the size of the
store. *Scratch* is an unlinked file in the spill directory. In the jailed
profile it is the inherited arena, which counts as memory.

| What | Grows with | When it is full |
| --- | --- | --- |
| Bars | Bars: 48 bytes for a bar of the chart, 56 for a bar of another symbol | They stay in memory. On a host of your own they are the arrays of the host |
| Equity curve, no report sink | Bars: 24 bytes for a script bar, and 24 more for a point of a FULL report | With a row allowance or a [memory limit](#memory_total) older points go to scratch, and a report array that does not fit is a scratch file mapped into memory. Without them the curve stays on the heap |
| Equity curve, with a report sink | Bars: 24 bytes for a script bar, on scratch | Memory holds the point that can still change and one batch of 64 KiB |
| State hashes, when they are recorded | Bars: 8 bytes for a script bar, and 8 more in the report | The same as the equity curve without a sink |
| Recorded outputs | Bars: 8 bytes for each value, and two times of 8 bytes for each output bar | Scratch, with a row allowance or a memory limit |
| Coverage rows of a run on every history tick | Bars: 120 bytes for a chart bar, and 16 for each of its calculations | Scratch. Memory holds 64 KiB and the row of the current bar. The report takes the rows from there one at a time. In the jailed profile and with `--report-sink-fd` a run makes no other file for these rows: the report reads their text from the engine's work files, a piece at a time. Only in the jailed profile does `total_bytes` count all of it, because the work files lie in the scratch area there, and that is memory. The [plan](#memory_container) counts them |
| Closed trades | Trades: 216 bytes for a trade, and its text | Scratch. Memory holds 64 rows and a [read cache](#memory_defaults) with a fixed size. With a report sink and a script that never reads its closed trades, published rows are [given back](#memory_places). The [plan](#memory_plan) has room for [a number of trades](#memory_closed_trades) |
| Closed trades of a FULL report | Trades: 112 bytes for a trade | Above 3.9 MB, or the [size that you set](#memory_trade_windows), a scratch file mapped into memory. A report sink avoids this array |
| Rows that belong to waiting orders, open lots and their exits | The orders, lots and exits at one moment, and the fills of one bar | Scratch. The [plan](#memory_formula_file) counts the most that `max_unfilled_orders` and `pyramiding` allow, in `live_work_bytes` |
| Command journal | Orders and fills | Scratch. Memory holds at most 2,048 events |
| Waiting orders | Open orders: [a record](#memory_record_sizes) for each, and its text. A native order that waits for its entry to fill has a row beside it, and so has this entry | Text of more than 15 characters stays in memory. The rest goes to a scratch file mapped into memory, above 256 MiB or above the [share that a limit leaves](#memory_process). `max_unfilled_orders` limits the orders, but doesn't count those that wait for an entry |
| Last report point of a native run whose report the engine records | Open orders: up to 500 bytes for an order, and the same again for a second copy. Open lots: 24 bytes for a lot | Memory holds at most 4.8 MB for the orders, and the bytes of every lot. The plan counts both. An order on scratch stays there and is read when somebody asks for the digest |
| Standing exits | Open orders: [a record](#memory_record_sizes) for each `strategy.exit` call, one for each open lot that it covers, and their text. With `close_entries_rule = "ANY"` every close is such an exit, and so is a margin call | The same. `max_unfilled_orders` counts the calls too |
| Open lots | Open lots: [a record](#memory_record_sizes) in each list that has the lot, and its text | The same. `pyramiding` limits the lots of `strategy.entry` |
| History of series and indicators | The bars back that the script asks for | Scratch. All of them share one cache |
| Seeds of `math.random` | Different seeds: 16 bytes for each one after the first of a place, and the free slots of its table | Scratch, in the same cache |
| Maps of the script | What the script stores | Scratch, above 256 MiB for all maps of a run. With a [memory limit](#memory_total) above a part of the script's share: 2.3 MiB with [`auto`](#memory_process), and nothing with the smallest limit |
| Matrices and drawings of the script | What the script stores | Scratch, above their [windows](#memory_script_windows) |
| Lists, texts and objects of the script | What the script stores | They stay in memory |
| Request and calendar caches, work buffers | Nothing | A cache drops an entry and works it out again |
| Session texts that a script makes | Nothing: at most 129 are kept | An older text is parsed again when the script uses it again |
| Report text | Nothing: pieces of at most 1 MiB | It goes to stdout, to a temporary file or to the sink |

**Orders and lots.** A row allowance cannot move live orders and open lots out of
memory. [One table](#memory_record_sizes) has the sizes of their records on 64-bit
libstdc++, **text apart**. A waiting order is an `Order`. An open lot is a `Lot` and an
`Account::Lot` of the order machine and a `PyramidEntry` of the engine, and in a
script's run it has a row in the trade list too. A `strategy.exit` call is a `Cover`,
and each open lot that it covers adds one `Exit`. The lists of these records share one
limit of their own: above it, a list lies in the run's scratch file.
`max_unfilled_orders` counts every standing `Cover` beside the waiting orders. In a
script that names many lots in its calls, a table finds the lots of a name, another
its `Cover` entries and a third its waiting orders (at most 40 B a row); up to eight
rows need none.
In a script that cancels by name, add 4 B for each `Cover` and each `Exit`.
Each member of a group has a row in a list of the members.
The row of one that has left stays for the next one.
These sizes exclude separate
allocations for text, vector spare capacity, indexes and the contents of
the scratch-backed slices. A partial fill can leave a smaller live lot;
the last cut removes it. Vector capacity can survive that removal.
A text of more than 15 characters is an allocation of its own, 64 B for 40
characters. A name in a record of the order machine takes 48 B more. A waiting
order holds its id twice. An open lot with one exit holds nine texts: its id
twice, its comment, and three for each of `Exit` and `Cover`. With a [memory limit](#memory_process) they are added up at the
end of a bar.

**With a report sink.** Closed-trade rows below the published base are released
only with an explicit no-history capability and a streamable policy (a read
below the base then refuses with `engine_invariant`). Retirement also releases
the ledger's cache pages, which the retained rows allocate again by first touch.
Otherwise the full history is kept. The trailing block of rows that share the
last exit time stays resident only when history is streamed. The sink file and
the JSON artifact of the default path route grow with the run too.

**A Pine host** (`PineStrategyHost`) cannot select `STREAMED` or `SUMMARY_ONLY`.
With a sink and the default report mode its equity buffers and ledger cache are
bounded as in the table: the curve through the scratch writer
(`ScratchCurveWriter` at `src/engine_report.cpp:2009`), selected by the host's
report policy (`KernelRecordedAtHostMarks` at
`src/source/pine_adapter.cpp:786`) and the install condition (`report_policy`
at `src/engine_report.cpp:2003`), and the ledger through its fixed descriptor
window and lazy read cache.

**Time, not memory.** With `R` live and pending orders, a size or a late indexed
copy of the pending book takes `O(R^2)`, a full indexed walk of `P` projected
rows `O(P R^2)`. A script's read of closed trades takes one scratch read for
each older row; this is not measured.

### Where a list, a matrix and a map end {#memory_script_ends}

The arrays, matrices and maps of a converted script end where TradingView's end. You
can set another end, or none.

| Kind | End | Option | Variable | C function | Error at the end |
| --- | --- | --- | --- | --- | --- |
| Array | 100,000 elements | `--limit-array-elements N` | `PINEFORGE_LIMIT_ARRAY_ELEMENTS` | `pf_array_elements_limit_set_checked` | `pine_runtime_limit` |
| Matrix | 100,000 cells | `--limit-matrix-elements N` | `PINEFORGE_LIMIT_MATRIX_ELEMENTS` | `pf_matrix_elements_limit_set_checked` | `pine_runtime_limit` |
| Map | 50,000 pairs | `--limit-map-pairs N` | `PINEFORGE_LIMIT_MAP_PAIRS` | `pf_map_pairs_limit_set_checked` | `pine_map_capacity_exceeded` |

`N` is the end of each single array, matrix or map. 0 takes the end away. If you give
nothing, the end in the table holds. The call that would go beyond the end stops the
run. Its message has TradingView's words and the end that this run has.

A string of a script ends at 40,960 characters, counted as `str.length` counts them. No
setting moves this end; the call that would go beyond it stops the run with
`pine_runtime_limit`.

* **`pineforge-run` and `run_json.py`** take the options and read the variables. An
  option wins over its variable. In the container, set the variables.
* **`pineforge-live`** takes the three options, too, but reads no variable. The ends
  belong to the deployment: a ledger is resumed with the ends it was started with.
* **A C host** calls the function before it makes the strategy, on the same thread.
  Afterwards it calls the function with `NULL`, which means "not set". The strategy
  keeps the end that it was made with.
* **A native C++ program**, a host on `NativeStrategyHost`, has no end unless it sets
  one. The end of an array is not for the containers of your own C++ code.

A report names each end that is not the one in the table, with 0 for none:
`list_limits` in `applied_runtime` and in `diagnostics`. Such a run has a state hash of
its own too. A run with the ends of the table has the report and the hash of a run
without any setting.

Arrays stay in memory. Without an end, a script can take all the memory that it gets
from the machine or from a [limit for the whole program](#memory_process).

The ends of matrices and maps are in the engine. The end of an array is in the compiled
strategy, whose code asks the run for the number. A strategy that an older version
compiled does not do that. Convert and compile it again.

## When a bound is exceeded {#memory_failures}

| Signal | Meaning |
| --- | --- |
| `scratch_capacity_exceeded`, argument `resource` | `successor_roots`: more replaced orders than `R` admits; `cohort_orders_live`: admission would exceed the host's explicit live-ID limit in the bounded profile; `cohort`: a nonzero generic Store live-object policy; `layout`: a layout refusal. The other names belong to tables that are removed. Refusals precede store changes. The default of that policy is 0, which sets no limit. Native embedders/tests alone set this policy; scripts need recompilation with new headers for the default. Admit a larger `R`, or close/cancel live orders sooner, before another attempt |
| `report_sink_failed`, reason `arena_exhausted` | The inherited arena filled. A host may re-place the run on a larger arena; one that makes a single attempt returns the failure. The plan names [the size that the area should have](#memory_closed) |
| `run_resource_quota_exceeded`, resource `scratch_bytes` | The work files of the run need more than [their limit](#memory_work_files). The message names the limit and the option to raise. When the limit is their share of a [container](#memory_container), it asks for a larger container. A quota of the host has the same code |
| `scratch_io_failed` | A scratch read, write, create or resize failed, including real syscall `ENOMEM` |
| `report_sink_failed`, reason `scratch_io` | The native command journal could not read or write its scratch file, or the page did not match its directory record and seal. File-offset exhaustion, disk errors and missing bytes remain typed failures. A failed spill leaves the event resident for retry |
| `scratch_configuration_invalid` | `PINEFORGE_COMMAND_SCRATCH_MAX_BYTES` or `PINEFORGE_WORK_FILE_LIMIT_BYTES` is not a positive decimal. The message says which of the two it is |
| `out_of_memory` | A required C++ allocation failed, including script scratch, arena directories/metadata, store workspace, owning decode, caller-owned output values or error-diagnostic construction. It is not relabelled as I/O or a capacity failure. With a [limit for the whole program](#memory_process) it also says that the run needs more than this limit. The message then names the limit, its parts and the option to raise. When the limit is the program's share of a [container](#memory_container), it asks for a larger container. When [long names of many orders](#memory_process) are the reason, it starts with their size and the room that the run has for them |
| `setting_rejected`, input `process_memory_limit` | The limit for the whole program is below `minimum_bytes`. No bar was read |
| `setting_rejected`, input `container_memory_limit` | The [container](#memory_container) is smaller than `minimum_bytes`, below which this run does not start. No bar was read. The message names the size to order first |
| `pine_string_error`, reason `regex_resource_limit` | `str.match` stopped a search that needs too much work space. That happens with a very long text and a pattern that repeats, such as `([ab])*c`. Use a shorter text or a simpler pattern |

Failure to allocate the optional command-cache slab disables both the cache and
its resident prefix for that backing's entire lifetime. Reads and writes use the
same backing, observer and byte budget, preserving the transcript; no later
access retries the allocation. The existing C++ backing diagnostics,
`CachedScratchBacking::read_cache_stats().allocation_bypass_count`, report `1`
immediately after the failure and retain that value across accesses; a cache
disabled by policy reports `0`. A bypassed cache holds no slab. The ledger's
private directory and entry pages are also optional: allocation failure sets a
bypass flag. An explicit row setting retries no missing allocation until
`clear()` starts a fresh ledger state; the byte default retries only once the
retained population has doubled since the failed attempt (a failure at zero
rows retries at one). Existing cached hits remain usable; misses,
appends and replacements continue through backing. The ledger exposes
`TradeLedger::read_cache_stats().allocation_bypass_count == 1` with typed reason
`TradeLedger::CacheBypassReason::allocation_failed`; policy zero reports zero
failures. Required allocations still fail with `out_of_memory`; backing
I/O failures retain their original typed failure, including `scratch_io_failed`
for syscall `ENOMEM`.

Hosted callers read the shared resident total through the additive
`pf_report_cache_stats(s, &resident_bytes, &allocation_bypass_count)` export,
after report finalization and before strategy release. `run_json` writes
`diagnostics.cache_resident_bytes` only when the getter reports a positive allocation bypass count. This is the
current live command-cache control/slab, ledger workspace/directory/pages
and recorded series total, not arena claims, backing extents or a sum of cache peaks. The production
sink is `RunCacheDiagnostics::resident_bytes` in `src/run_cache_diagnostics.hpp`:
each live allocation owner registers one reader; the ledger reader uses the
same `State::cache_resident_bytes` formula as `TradeLedger::cache_resident_bytes`.
There is no second ledger byte counter or charge for the command core's borrowed
slab. Registrations detach when their owner or sink dies. Admission detaches
the previous run's registrations and resets events; the live input registry
remains charged across admissions.

When optional command-slab or ledger-directory/page allocation fails,
`diagnostics.cache_bypass_reason` is `"alloc_failed"` and
`diagnostics.allocation_bypass_count` is the run's total number of sticky
allocation bypasses, including released command owners. All three fields are absent
at zero. Explicitly disabled caches add no failure event. Older modules without
the getter omit all three fields. The getter adds no fields to
`pf_report_sink_diagnostics_v1` or other C structs. The current module uses ABI 10.

See [Run-failure codes](@ref run_failure_codes) for the arguments and the
retry rules.
