# Native live runner

**This page describes the next version, which isn't released yet.** If you have 2.0.2, read
[the guide for 2.0.2](https://github.com/pineforge-4pass/pineforge-engine/blob/docs-live/runner/README.md).

**We have tested live runs with made-up and recorded prices, and never with an order at a real
broker.**

**Don't let `pineforge-live` 2.0.0 or 2.0.2 send real orders from closed bars (`--mode bars`): every
market order leaves one chart bar late,** on an hourly chart an hour, on a daily chart a day. Finer
bars don't change that, and a stop or a target leaves when its chart bar is over at the earliest.
Feed single trades (`--mode ticks`); a script with `request.security` or `varip` is refused there. Or
let the strategy trade on the close, with `--override process_orders_on_close=true`, and test it with
the same setting: then a market order leaves in time, but a stop, a limit or a target still waits for
the end of its chart bar.

**A script that has `request.security` or `varip` AND a stop, a limit or a target can't trade in time
with `pineforge-live` 2.0.0 or 2.0.2 in either way: don't let it send real orders.**

**On a market that closes, as shares and futures do, a program that feeds single trades should hand
in each close as well:** `{"type":"time","ts":1798491600000}`, with the close in milliseconds. On a day
that closes early take that day's close, and name the day with its hours to the run before it comes
(`--syminfo session_corrections=20261224=0930-1300`): else `session.islastbar` is true on no bar of that
day, and an exit that waits for it doesn't come at all. Send the line
before the first trade that is stamped at the close or later, and only when no earlier trade can still
come: otherwise the run stops. With trades alone a last chart bar that the close cuts short, such as
15:30 to 16:00 on an hourly chart of a US share, isn't over at the close but with the first trade
behind its full hour, mostly the next trading day's: a position that the script closes at the end of
that bar (`immediately = true`) stays open until then. An ordinary market order of that bar fills with
the next bar's first trade: the next morning's, if you hand in no trades from the evening. **Ask your
broker first what becomes of an order that comes behind the close: if it refuses it, leave this line
out, else your account keeps the position.** More in
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810), in the row
on the day's last bar.

**Such a program should also leave out the trades from outside the hours that you have named, before it
numbers them,** such as a US share's before 9:30 and from 16:00 on with `0930-1600`: the run makes chart
bars of them and sends orders on them, in the evening and early in the morning, and on a US share an
exit on the day's last bar (`session.islastbar`) comes only the next morning, or never. Then it has to
hand in each close as said above: without these trades the day's last bar is over only the next morning,
also on a chart of 5, 15 or 30 minutes. If your run has had such trades already, leaving them out from
now on isn't enough: begin anew. How, says
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810), in the row on
these trades.

**Before you start a live run, give your inputs and settings to the program as options, such as
`--input "Length=9" --override default_qty_type=fixed --override default_qty_value=1`.**
`pineforge-live` doesn't read `PINEFORGE_INPUTS` and `PINEFORGE_OVERRIDES`, the settings that the
image takes for a backtest, and it doesn't say so yet: it then trades with the script's own values
and sizes ([known issues of live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)).
Before you name an address for the orders, run it once without one, and look at the size in the
first order, under `contracts`: `pineforge-live actions --ledger L --after 0`.

## In 2.0.0 and 2.0.2, a price of 0 in your feed can send out real orders

**`pineforge-live` takes a price of 0 for a real price, and no warning says so: in our test, with a long position and a stop at 95, it sent out a sell order at 0, and two bars later a new buy order.** This happens if your feed writes zeros while trading is halted, or for a minute without a trade. Unless your market can really trade at 0, as a spread can, put these three lines today where your own program sends its events to `pineforge-live`:

```python
# event: each event that you are about to send, also one inside a `batch`; BAR_MS: how long a bar of your feed is, 300000 for five minutes; left_out: how many trades you have left out so far, 0 at first
if event["type"] == "bar" and any(event["bar"][price] <= 0 for price in "ohlc"): event = {"type": "time", "ts": event["bar"]["ts_open"] + BAR_MS}
if event["type"] == "tick" and event["price"] <= 0: event = {"type": "time", "ts": event["ts"]}; left_out += 1
if event["type"] == "tick": event["seq"] -= left_out
```

The next version will take such a bar or trade as time without a trade, unless the market has traded below 0 or you say that it can stand at 0.

---

Regenerated strategies can provide the additive [checked settings extension](../docs/checked-settings.md).
The runner validates inputs and overrides before ledger binding, includes the
effective receipt in the deployment identity, and returns it in the run summary.
Libraries with the matching ABI but no checked settings extension remain usable
with a warning and their legacy settings behavior.
If the capability symbol is present, any settings API version other than 1 is
refused rather than treated as a legacy library.

`pineforge-live` is an optional C++17 executable built with this engine. It
loads a compiled strategy, warms it on confirmed historical bars, keeps that
same native strategy instance alive, and sends simulated fill actions to a
broker-neutral webhook. Normalized-feed transport, aggregation, strategy
execution, SQLite journaling, recovery and HTTP delivery run in C++.

The commands on this page call the program `pineforge-live`. The [ready programs](#ready-programs)
have it in `bin`, and the [build](#build) puts it at `build-live/bin/pineforge-live`. The file
after `--ledger` belongs to one deployment: the same run goes on with it, and a run with another
strategy, warmup, symbol or setting is refused and needs a file of its own. With an address for your
orders that alone sends old orders once more: see [Begin a run anew](#begin-a-run-anew).

Both hand-written C++ strategies and `pineforge-codegen-oss` output can expose
the same strategy C ABI. The new additive native stream API is version 1;
rebuild strategy libraries against this engine's ABI 10 before using the runner.
A library stamped 9 or older is refused at the ABI check, and a matching library without
the native stream extension is refused before execution.
<!-- expectation corrected: 8 -> 10, because pineforge.h defines 10 and this page had stayed behind. -->
The engine and runner are Apache-2.0. The separately distributed compiler
retains its own source-available/commercial terms.

## Boundary

The engine only computes. Hosts push bars or ticks; it never connects to an
exchange or ingests venue fills. The consumer owns venue execution,
reconciliation and risk. The outbound webhook is alert-style delivery of
computed order actions, not an exchange connection.

## Choosing a backtest runner

`scripts/run_strategy.py` uses `pineforge-run` by default when the executable
is available and supports the whole request. It looks at
`PINEFORGE_STRATEGY_PROGRAM` and then `build/bin/pineforge-run` in the engine
checkout, or beside the harness (`--harness-dir`,
`PINEFORGE_PARITY_HARNESS_DIR`) in an installed release. Otherwise it runs the
same strategy library in Python with ctypes.
It prints the choice on stderr, including the reason when it uses ctypes.
This automatic choice never builds the program.

Use `--runner ctypes` to run in process or `--runner program` to require the
C++ program. An explicit program request can build a missing `pineforge-run`
in an existing build directory. If the program is missing or cannot handle
an option such as `--trade-reasons-csv`, that request fails. `--runner docker`
runs the generated source in the release image.

Without `--runner`, `PINEFORGE_STRATEGY_RUNNER=ctypes` or
`PINEFORGE_STRATEGY_RUNNER=program` makes the same explicit choice. Leave it
unset or empty for automatic selection.

### What stays with Python

The script has no way to hand the following on to `pineforge-run`. Left to
choose, it runs in Python and names them on stderr, for example
`engine.runner: ctypes (pineforge-run does not carry: account_currency_fx_series)`.
With `--runner program` it stops before the run with
`error: --runner program does not carry: account_currency_fx_series`.

| You give | The message names |
| --- | --- |
| `account_currency_fx_series_json` in `inputs.json` | `account_currency_fx_series` |
| `account_currency_fx_daily_close_json` in `inputs.json` | `account_currency_fx_series, account_currency_fx_day_begins` |
| `session_holidays` or `session_corrections` in `inputs.json` | `syminfo_session_days` |
| `variable_tick_size` in `inputs.json` | `syminfo_variable_tick_size` |
| `--trace-json` | `trace_enabled` |
| `--dump-book` | `dump_book` |
| `--broker-state-hash` | `broker_state_hash_recording` |
| `--fingerprint-json` | `fingerprint_settings` |
| `--trade-reasons-csv` | `--trade-reasons-csv` |
| `--realtime-tail` | `realtime_tail_horizon` |
| `--probe-suppress-tail` | `probe_suppress_tail` |
| `--path-order high` or `--path-order low` | `path_order` |
| `PINEFORGE_REPORT_SINK=1` in the environment | `PINEFORGE_REPORT_SINK` |
| a limit or a check of the program's own in the environment: `PINEFORGE_MEMORY_LIMIT_BYTES`, `PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES`, `PINEFORGE_WORK_FILE_LIMIT_BYTES`, `PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES`, `PINEFORGE_MEMORY_RECORD`, `PINEFORGE_LIMIT_TA_LOOKBACK`, `PINEFORGE_LIMIT_ARRAY_ELEMENTS`, `PINEFORGE_LIMIT_MATRIX_ELEMENTS`, `PINEFORGE_LIMIT_MAP_PAIRS`, `PINEFORGE_MAX_INVENTORY_BYTES`, `PINEFORGE_REPORT_CHANNEL`, `PINEFORGE_STRATEGY_SO_SHA256` | the variable |

Started directly, `pineforge-run` takes the first four facts in its `--syminfo`
file: the rates as `currency_rates`, the others under the names above.

## Batch runner feed flags

For `pineforge-run`, supply both flags together or omit both:

- `--aux-security-feed <path>` supplies a CSV for same-symbol `request.security`
  calls. Use `timestamp` in milliseconds and `open,high,low,close,volume` columns, or
  TradingView's chart export (`time` in seconds or dated). Without a volume it is na.
- `--aux-security-input-tf <tf>` gives the CSV bar interval. It must be finer
  than the chart interval and divide it evenly.

Chart bars still drive fills. A selected window takes the whole file too. Every
chart bar reads its own auxiliary rows, and no bar reads those behind the last one.

The next four flags belong to `pineforge-run`. The container's Python runner
(`docker/run_json.py`) does not accept them.

- `--aux-security-finer-feed <path>` and `--aux-security-finer-input-tf <tf>`
  supply a second CSV in the same format and its bar interval. Give both
  values together, alongside the first feed. The interval must be fixed,
  positive, strictly shorter than the first feed's and divide it evenly.
  For example, a `5S` feed beside a one-minute feed can serve a `15S` request.
  A request below the first interval can use the second feed only if its
  interval is a whole multiple of the second one. Timestamps must increase
  strictly. The run refuses a row that falls in a gap between chart bars.
  `applied_runtime.aux_security_finer_feed` records `input_tf`,
  `source_file_sha256` and `source_values_sha256`.
- `--magnifier-chart <path>` supplies the chart's own OHLCV CSV, for example
  daily bars when `--ohlcv` supplies minutes. The chart bars set the prices
  and volume at matching opens; the finer bars give the price path within
  each bar. Give `--bar-magnifier true` explicitly. Selected windows refuse
  this option. Opening times must increase strictly, prices must be finite,
  the low and high must enclose the open and close, and volume must be
  absent or finite and nonnegative. `applied_runtime.magnifier_chart` records
  `source_file_sha256` and `source_values_sha256`.
- `--trade-totals <path>` **writes** a separate binary file. The runner
  creates or truncates a writable regular file; `--profile jailed` refuses
  this path. Read it only after success. Each report trade, including an
  open position marked at the end, has one 16-byte record in report order:
  a native-endian binary64 running profit followed by a native-endian
  unsigned 64-bit count of trades already closed when the lot opened.
  The running profit is the sum of the trades' profits in order, less the
  entry fees of lots that are still open at that close. Each mark adds only
  its own profit to the sum of the closed trades. The output path is not
  part of `applied_runtime`.

Each flag needs a nonempty value. Missing values and unsupported flag
combinations give `run_request_invalid`. Both bar files must be readable
and contain at least one bar. An empty second feed gives
`security_feed_refused`; an empty chart gives `chart_bars_unreadable`.
The file hash covers the CSV bytes; the values hash covers the parsed bars.

The `--symbol-feeds` JSON index can also supply two kinds of numeric data.
Paths are relative to the index. An empty value cell means no value.

- Within a symbol, `"feeds":{"5":"bars.csv"},"extras":{"5":["delta"]}`
  reads the `delta` column alongside the five-minute bars. Use the same
  timeframe spelling in both objects. A missing column, a binary feed with
  named columns or a nonnumeric value is refused. The feed entry under
  `applied_runtime.symbol_feeds.symbols` includes `extras` and
  `source_file_sha256` alongside the bar values hash.
- At the top level, `"recorded":[{"key":"score","file":"score.csv"}]`
  supplies request results by chart open. Keep `"symbols":{}` if there
  are no other symbols. Each entry needs exactly `key` and `file`, both
  nonempty strings. Duplicate keys are refused.
  The CSV columns are `chart_open_ms,value`, with strictly increasing
  opening times in milliseconds. Missing rows give no value on those bars.
  `applied_runtime.recorded_series` lists `rows` and `source_file_sha256`
  for each key.

Run `pineforge-run --so strategy.so --capabilities-json` to see which of
these the library supports. `capabilities.options` can list `--trade-totals`,
`--aux-security-finer-feed` (covers both flags), `--magnifier-chart`,
`extras` and `recorded`. If none are available, `options` is absent.
Requesting an unsupported feature names it and reports
`strategy_library_incompatible` with reason `setter_missing`.

For higher timeframe requests on the chart's own instrument, give `pineforge-run`
a `--symbol-feeds` index such as
`{"symbols": {}, "own_feeds": {"1D": "chart-1D.csv", "1W": "chart-1W.csv"}}`.
`symbols` is required but may be empty. Use the same timeframe keys and CSV
or `.bin` files as for other symbols, with paths relative to the index.
Both groups count toward `--max-symbol-feeds`. A completed period uses the
matching bar's open, high, low, close and volume. Weekly and monthly requests
without their own feed can use the supplied daily bars. A period with no
matching bar keeps its chart aggregate. `applied_runtime.own_feeds` records
the count, first and last timestamps and values digest for each supplied timeframe.

## Batch runner names and comments

A trade in the report of `pineforge-run` has no names and no comments. With
`--trade-text PATH` the program writes them to a file of their own: the entry ID, the
exit ID, the entry comment and the exit comment of every trade, also of a lot that is
still open at the end. The file has the same form as that of
`pineforge-live run --trade-text PATH` ([below](#cumulative-reports)). The report stays
the same. Row 0 of the file is the first trade of the report, `n` 1, and so on, and both
have the same `entry_incarnation`. The run ID in the file is the text of `--run-id`, or
empty without it.

The path must be new, and its folder must exist and be writable. Otherwise the run is
refused before a bar is read. The file is written when the run is over, before the
report. Use it only when it has its closing line and the program ended with status 0.

The engine can drop the trades that it has sent to a report sink. So a run with this
option has no sink and keeps the rows of its report until the end. It can't be combined
with `--report-sink`, `--report-sink-fd`, a report channel, `--metrics-only` or the
jailed profile. It also refuses a memory plan, a memory record and a limit for the
process or the container, because these rows have no number there. When you need the
texts, run once more without them: without the sink, the channel or the limit.

## Cumulative reports

```sh
pineforge-live report --ledger orders.sqlite3
pineforge-live report --ledger orders.sqlite3 --deployment DEPLOYMENT --at-input 20
pineforge-live report --ledger orders.sqlite3 --verify-full
```

`report` exports canonical `pineforge-native-report/v1` JSON. `--at-input N`
is a committed-message cursor (the number of messages, not the zero-based input
index, action sequence or bar count); 0 denotes warmup. Omit it for the latest
committed report. An unavailable cursor or mismatched optional deployment exits
1. Reading is safe while a runner owns the ledger. Export uses the nearest
verified report checkpoint at or below the requested cursor and folds only the
following deltas. The checkpoint carries the cumulative report bytes, its
report-integrity chain value and a payload hash. Default export and restart
verify the report-integrity chain only from the nearest verified checkpoint
onward; replayed report deltas below it are not compared individually.
`report --verify-full` bypasses checkpoints and re-verifies every committed
report-integrity row, including rows after a requested historical cursor.
With no usable checkpoint, export retains this full-chain verification.
Each export path checks its selected report-integrity rows in one read snapshot
against their inputs, stored state hashes and immutable actions. A missing or
mismatched report-integrity digest refuses export.
A mismatched checkpoint witness falls back to full report reconstruction and
records a typed diagnostic. These SHA-256 digests detect ledger corruption, not
edits by someone able to replace both data and digests. A consistent edit of a
checkpoint's payload and payload hash in the same row is not detected at
default export; restart's equality check against the recomputed cumulative
report refuses it. Only `run` recomputes engine state by replay.
`run --report-jsonl` continues to mirror one cumulative
`pineforge-native-report/v1` document per newly committed input, with unchanged
bytes and field order. `run --report-jsonl=full` is an explicit alias with
identical output. The new opt-in `run --report-jsonl=delta` mirrors the ledger's
`pineforge-native-report-delta/v1` patch with an additional top-level integer
`input_cursor` as the FIRST key of the line (the stored ledger row has no such
transport key). `--report-jsonl=delta-v2` selects the separate
[versioned change-only format](#delta-v2-report-stream). Other option values are refused.
Both streams begin after startup reads, warmup, recovery and the first new
input's commit; the first committed input has cursor 1. Neither warmup nor
replay of source-prefix messages is mirrored. To apply delta output, start with
the cumulative document at the preceding cursor (`report --at-input 0` for a
new run's warmup). Both streams end with the operational run summary.
Without `--report-jsonl`, stdout contains exactly one line: that exit summary.
A closed stdout pipe fails clearly with exit 1, never SIGPIPE; the last input
and report are already durable, and export remains available.

`run --trade-text PATH` writes a separate `pf-trade-text` version 1 JSONL
companion after successful intake and delivery finish. It is off by default.
The path must be new; existing files and input/ledger paths are refused. Its
parent directory must exist and be writable, and the strategy must expose the
current engine layout: both are checked before the run starts, so a refusal
creates no ledger and prints no summary.
Stdout keeps its existing report and summary bytes. The companion run ID is
`deployment:inputs_committed`, binding its zero-based row indices to the
report at that deployment and cursor. Each row includes the entry incarnation,
entry ID, exit ID, entry comment and exit comment, including report-only
range-end rows when present. Text is never parsed as a number or truncated.
JSON escaping and invalid UTF-8 replacement match the sink string encoder;
valid UTF-8, including decimal digits, survives byte-for-byte after JSON
decoding. A closing record supplies the row count and SHA-256 of all preceding
bytes, including line feeds. There is no field, line or stream size cap.
The 4096-byte read quantum is only a transfer size. A failed run or
storage-budget stop produces no successful companion; an I/O failure while the
file is written, after the run's stop is recorded, loses the exit summary and
can leave an incomplete file, which also blocks a restart with the same path
until it is removed; it must not be accepted without a valid trailer and a
successful runner exit.

The input, engine hash, actions, report delta and its integrity digest commit in
one SQLite transaction. Append-only `pineforge-native-report-delta/v1` rows
contain changed scalar fields and appended/replaced array suffixes, not
historical full-report copies. With the default ratio interval, export folds
these rows through the selected cursor into byte-identical canonical report JSON.

The accumulator and ratio-interval scheduling described below apply only to
modules whose optional `strategy_stream_engine_layout_version()` export matches
`PF_STREAM_ENGINE_LAYOUT_VERSION`. A module omitting the stamp or returning 0
keeps the public-report path: full `strategy_stream_fill_report` snapshots and exact
ratios at every input, even for K > 1. It adds neither `ratios_as_of_input` nor
`ratio_context` and emits no terminal interval refresh. The runner prints no
warning about a missing stamp, except when `--native-event-retention` is given
(see that option). A nonzero mismatched stamp is refused during module
admission, before `strategy_create` or any C++ handle read. The runtime
requires the stamp of its own `include/pineforge/pineforge.h`, which rises with
each change of that layout, and the refusal names both numbers. Rebuild modules
declaring an older stamp with the exact paired engine headers and script-run epoch.

The runner-owned accumulator carries trade-stat folds and the equity series
needed for exact ratios. For modules with the matching stamp, the report's
equity curve and its settled rows leave the process (the curve only with
`--native-event-retention window`). The cumulative JSON
document holds its scalar members and the rows of the newest input in the
process; rows that a later input can no longer change are serialized once and
appended to anonymous files in the ledger's directory, in every mode. With
`window` only, the curve for the exact
ratios is a binary scratch file in the same directory, read through one 64 KiB
window, and the points the accumulator has taken leave the engine's own vector
too; a default run keeps the curve in memory, as 1.13.0 did, and creates no
curve scratch file. A module run with `--native-config` keeps, by default, the whole event
record its configuration declares (one row per driver point for the life of
the stream), as 1.13.0 did, so its memory still grows with the inputs.
Pass `--native-event-retention window` to keep memory bounded. The option
(options, below) changes no report byte, run spec digest or state hash. Under
`window`, what a strategy host that polls `native_events()` keeps depends on
the event kind:

- command events: nothing is lost once the host acknowledges what it has read
  (`native_acknowledge_events`, from its run begin; 0 is legal), as under the
  C++ default; one that never acknowledges is treated as served by its
  callbacks, and its window closes at every script bar;
- driver points and account rows: none is kept, acknowledged or not
  (`commands` keeps account rows).

Whatever leaves unread is counted, per kind, by `native_events_dropped(kind)`
(C: `strategy_native_events_dropped_v1`), so a poller that fell behind knows
how many it missed; a host that only uses its callbacks is unaffected.

`--process-memory-limit` includes `window` and also sets an upper number for
the whole process. What this section says of a run with `window` is true for
every run with that limit, also with a converted strategy. See
[the memory of a live run](../docs/pages/memory-management.md#memory_live).

Even under `window`, some state still grows with the run: the engine's closed
trades (`trades_`, whose older rows sit in the engine's own scratch files
behind a fixed cache) and, when broker-state hash recording is on, one 8-byte
hash per script bar (`broker_state_hashes_`), which the live report reads and
never releases.
What else grows with the run is on disk: the ledger, the serialized settled
rows (about the size of one cumulative report) and, with `window`, 24 bytes
per report point of curve scratch. These files are unlinked when created and vanish with the
process; the next start makes them anew. The ledger's directory
therefore needs that much free space beyond the ledger itself, and
`--max-ledger-bytes` does not count it. The engine's own scratch files (the
spilled part of its trade ledger and its command journals, among others) are
not in that directory: they are unlinked files in `TMPDIR`, or in `/tmp` when
it is unset, so `TMPDIR` needs a disk-backed directory with room for them (the
memory guide lists them). Under `window` the curve scratch needs a disk-backed
directory: with the ledger on a memory filesystem (tmpfs or ramfs) the runner
prints one `warning:` line at startup and keeps the curve in memory, as it did
before. In every mode the settled rows are still spooled there, but the files of a memory
filesystem are memory too, so the runner prints a `warning:` line
naming the filesystem. A directory that cannot hold a new file gets the same
treatment for the settled rows: one `warning:` line, and they stay in memory.
A spool file whose write returns an error during the run (a full disk, an
exceeded quota, an I/O error), or that would take the file past the process's
per-file size limit (`ulimit -f`, RLIMIT_FSIZE; read before the write, so a
spool never raises SIGXFSZ), does not stop the run either: the runner prints one `warning:` line
naming the cause (`cumulative report spool write failed: ...`), keeps the rows
it could not write and every later settled row in memory, as 1.13.0 did, and
goes on with the same bytes; from then on its memory grows with the inputs, in
every mode, `--native-event-retention window` included. Free disk beside the
ledger, and a restart, bring the spool back. Under `--process-memory-limit` no
row stays in memory this way. A file for these rows that cannot be made or
written then ends the run with exit status 1, and a restart replays the ledger.
The ledger and the curve scratch
file are not covered by this: a write of either past the per-file size limit ends the
process with SIGXFSZ unless the process ignores that signal (the ledger's does
so in 1.13.0), and a failed write of the curve scratch file (written only
with `window`; this is the `window` contract) ends the run (exit
status 1) before the input commits, and a restart replays the ledger. A read
error of a spool file (the files the cumulative `--report-jsonl` lines are
written from; `cumulative report spool read failed`) is not covered either and
cannot fall back, since the bytes are only in the file: it ends the run with
exit status 1 after the input is durable, and a restart replays the ledger
(1.13.0 read no such files).
These apply without any option, for every module with the matching
stamp: the spool files and their fall-back to memory, the settled rows'
memory-filesystem warning, and the checkpoint fold from cursor 0 (below).
Only `--native-event-retention window` or `--process-memory-limit` adds the
curve scratch file and the release of the engine's curve points (only once
the stream is realtime; the engine refuses an earlier release with an internal
error, and a whole-report read puts the points back first).
Report lines, ledger rows, checkpoint payload bytes
and exports are the same as without them. The BLOB storage of a large
checkpoint payload (below) applies only with `--native-event-retention window`
or `--process-memory-limit`.
The first report carries every trade the warm-up closed and a point of the
equity curve for each of its bars. These rows go to those files one at a time,
and the ledger compares, hashes and stores the report from them.
Cumulative stdout writes its line from those files instead of rebuilding it;
legacy report verification and checkpoint equality still serialize the fold of
the ledger's suffix patches, for one row. Selected, sink and whole-array
report routes first put the curve back in the engine and keep their existing
memory use. `test_native_live_report_memory` checks the claim: it prints
`mem n=<N> peak_rss_kib=<K>` for each completed size on Linux (a skip reason on
macOS) and fails when the runner's peak RSS at the largest completed size
exceeds the peak at the size before it by more than a fixed budget. On Linux
for ARM the peak is printed and not compared.

`--ratio-interval K` takes a positive integer and defaults to 1. **K = 1 (the
default) is unchanged behaviour:** every input's cumulative report and delta
carry the same exact four ratios as the batch routine. Closed-trade statistics,
net profit, equity high-water, drawdown/run-up and the other scalar metrics are
carried in report row order. For modules with the matching stamp, ordinary live
reports materialize and fold only new rows and replacement tails, including the
current open-lot rows. Security diagnostics still replace their current array.
Selected, sink and whole-array presentation routes retain their existing report
reader.

For modules with the matching stamp, K > 1 is an opt-in trade of per-input
freshness for work for exactly these `report.metrics.equity` fields:
`sharpe_monthly`, `sharpe_bar`, `sortino_bar` and `sortino_monthly`. They are
recomputed by the same batch routine when the committed-message cursor is
divisible by K, at the final input and at export.
Cursor 0 initializes the warmup ratios. Between boundaries the four values
retain their last computation, and every interval-mode
delta and cumulative document adds `ratios_as_of_input`, the committed-message
cursor of that computation. The additive `ratio_context.chart_timezone` carries
the civil-month clock required for exact read-only export, including when a
checkpoint supplies the prefix. Both keys are outside the delta's `fields`;
patch consumers copy them to the cumulative document. K = 1 adds neither key.

Finite files, `--check` snapshots and `--max-events` refresh a known final input
before it commits. When EOF or shutdown reveals the end of a pipe/socket after
its last commit, JSONL emits one extra ratio-refresh delta (or full document) at
that same cursor before the operational summary. It adds no input or action.
A storage-budget refusal also refreshes at the last committed cursor, using
the retained committed curve; the rejected input contributes no report fields.
This terminal refresh writes no ledger data.
Export, including `--at-input`, refreshes the four ratios against the selected
cursor's cumulative curve after verifying its immutable ledger rows, and sets
the exported freshness marker to that cursor. It leaves stored deltas and
checkpoints unchanged. Interval-mode ledgers bind K into their deployment
identity, so resuming requires the same K; K = 1 retains the existing identity.

The ratio recomputation is still O(series), including its batch return mean and
variance/downside passes. K = 1 pays that cost at every new input; a restart
takes the ratios of the inputs it replays from their committed reports and
computes only the newest. K > 1 pays it at
the scheduled boundaries and final/export reads. Other ordinary-live report
materialization and folding are O(new/replaced rows) per input, plus current
open lots and security diagnostics. A fixed K > 1 reduces ratio work frequency;
it does not make the ratio recomputations independent of history.

At a checkpoint boundary, the cumulative checkpoint is prepared from that
transaction's report state before admission. Its serialized
payload length supplies the extra-payload reservation. After the input commits,
the checkpoint is inserted in its own admitted transaction while retaining the
writer mutex, with a byte ceiling no greater than the input's reservation.
Charging that payload to the boundary input is intended
(`Ledger::commit_input` in `runner/store.cpp`): the boundary input can hit a
storage stop when the input alone would fit, up to the cumulative payload's
reservation earlier than strictly necessary. This cost buys the guarantee that
no input commits with a checkpoint admitted without room in its reservation.
A checkpoint build or write failure records `write_failed` and continues with
the input durable. If the separate transaction's actual page admission needs
more room than reserved, only the checkpoint rolls back; the diagnostic count
increases without latching a storage stop. Without `--native-event-retention
window`, up to cursor 512 preparation builds the cumulative document as a
tree, as before. Above it, and at every cursor with that option on a module that has the engine layout stamp, preparation
folds every report row from cursor 0 through spooled arrays in the ledger's
directory, where 1.13.0 started from the nearest earlier checkpoint. At the
geometric boundaries K, 2K, 4K, ... the checkpoints up to 2^m·K therefore read
(2^(m+1) − 1)·K report rows in all, less than twice the last boundary's
cursor. The read no longer goes through the nearest earlier checkpoint, so
that checkpoint's own verification (its payload hash and integrity digests) is
no longer repeated by it; the bytes written are the same. The read runs inside
the boundary input's own transaction, so that input's commit takes as long as
the read. Where no spool file can be created or written in that directory, the
fold keeps those rows in memory (the one warning above) and the checkpoint is
still written. Under `--process-memory-limit` such a fold fails, its checkpoint
is left out (`write_failed`, reason `build`) and the run goes on. With
`--native-event-retention window` or `--process-memory-limit`, on a module that has the engine layout stamp, a payload above 1 MiB is
hashed and written into its row in pieces, at any cursor (stored as a BLOB with
the same bytes; the column is declared `TEXT`, but SQLite keeps each value's
own type, so `SELECT payload` returns a blob for such a row and text for the
others, and `CAST(payload AS TEXT)` reads both), so its memory does not grow with
T, the full report size. With
neither option, or for a module without the stamp, the payload is built as one string and stored as TEXT, as in
1.13.0. The report row of cursor 0 does not follow the option: above 1 MiB
every run of a module with the stamp writes it in pieces and stores it as a BLOB
with the same bytes, because SQLite takes a TEXT value only whole. A checkpoint
above 1 MiB over such a row is written in the same way, with or without the
option. Except for these rows, a ledger of a run without the option has the
1.13.0 form.

SQLite, as it is usually built, takes 1,000,000,000 bytes for one value. The
report of a long warmup can have more: about 90 bytes for each bar and 800 for
each closed trade. Such a report, and each checkpoint that is as long, lies
in the table `report_parts`, in rows of 1 MiB that follow each other by
`part_id`. There `input_cursor` is 0 for the first report and else the input of
the checkpoint, and the payload in the report's own row is empty. The digests go
over the whole text, and all of it is written, read and compared in pieces. Only
a ledger that needs this table has it, and an older program refuses that ledger.

A checkpoint still reads O(N) report rows at a boundary,
which can delay the input loop, and it does not provide constant export time.
With a ledger byte budget SQLite keeps a transaction's pages in memory until
it commits, except for that streamed checkpoint write and a first report above
1 MiB, which are admitted whole first and spill their pages
(`--max-ledger-bytes`, below).

`--checkpoint-interval K` sets the first/base interval, default 1024 committed
inputs. Subsequent boundaries double: K, 2K, 4K, ... . For a fixed K with all
scheduled checkpoints present and usable, let N be the committed input count and
`P = K * 2^j <= C < 2P` for a requested cursor C. Let Q be the nearest verified
checkpoint, at least P. Export reads one checkpoint, one report snapshot to
verify its witness, and exactly `C-Q` tail deltas. Thus the report rows read
are exactly `C-Q+2` (`C-P+2` when Q=P), bounded by
`2 + min(K * 2^j - 1, N - K * 2^j)` for cursors in that interval.
This bounds report rows read, not all database lookups or output bytes.
The tail approaches half the history only just before the next doubled
boundary and resets to zero at that boundary; there is no fixed recent-tail
cap. In general, with an actual nearest checkpoint Q, the count is `C-Q+2`.
Without one, full reconstruction reads all `N+1` report rows, including
warmup. Checkpoint-verification fallback performs that full reconstruction
plus the rejected checkpoint probe; its counters describe the full path.
Failed writes or changes to K can leave missing boundaries; the fixed-K
geometric bound then does not apply. It holds for long reports too: an export
and a restart read a checkpoint above 1 MiB, and a first report above 1 MiB, in
pieces, and put their growing arrays into spool files. Checkpoints are folded
over such a first report as over any other. Every other report row still has to
fit the JSON parser's limit of 1 MiB.

This avoids quadratic report storage under bounded per-input report growth.
If cumulative payload bytes satisfy `B(c) <= H + b*c`, the geometric
checkpoints through N store at most `m*H + b*(2P-K)` payload bytes, where
`m = 1 + floor(log2(N/K))` and P is the latest scheduled boundary (N >= K).
This is O(N) for fixed H, b and K, plus O(log N) checkpoint metadata.
For the test's exact model `B(c) = H + b*c` with `H <= b*K`, this sum is
strictly less than `3*B(N)`; one startup checkpoint adds at most `B(N)`,
giving a strict `4*B(N)` bound. These ratios apply to that growth model,
not to arbitrary reports that shrink. Existing checkpoint rows are immutable
and retained; these bounds cover the geometric schedule's new rows at fixed K.
No checkpoint pruning policy is applied.

Opening a nonempty ledger without checkpoints attempts its first checkpoint at
the current cursor, before live intake. This startup step verifies and
reconstructs the full report history, taking O(N) report-row work; above
cursor 512 its document is spooled like any other checkpoint's. Ledgers that
first need reports or integrity digests populated
retry after startup replay, before new inputs. Later opens add no startup copy
when a checkpoint already exists.
Startup and post-replay checkpoints intentionally have no input reservation
behind them (`Ledger::checkpoint_recovered_report` in `runner/store.cpp`,
called again after the replay in `runner/main.cpp`).
With a large budget, either can spend most of the remaining headroom on an
O(T) payload before the first live input. The run can stop sooner, never over
budget; this is the intended cost of preparing the report shortcut at startup.

Recovery loads the [saved state](#the-saved-state) of the run and replays the
committed inputs after it. Without a saved state it replays the warmup and
every committed input. It verifies every replayed input's engine hash
and actions before delivery, verifies the recomputed report at the
checkpoint and later inputs, and uses the checkpoint only for the report-side
prefix. At the checkpoint boundary, restart compares the checkpoint payload
with the same carried cumulative document that live stdout used, including
interval-mode freshness metadata and in delta and no-stream modes. The stored
freshness marker reproduces known non-periodic final boundaries during replay.
Recovery saves a separate full marker parse only for canonical deltas whose
report equality is checked (at or after the verified checkpoint, or all rows
without one); rows below the checkpoint keep the full syntax parse.
A checkpoint that is not newer than the saved state is not read, so a fault in
it is not reported by that start.
Existing full-report rows remain immutable and readable; when recovery verifies
one, it compares it with the recomputed cumulative document. New inputs use
deltas. Only a run without a saved state needs the full replay.

The batch `fill_report` and existing C exports retain their behaviour;
`strategy_stream_engine_layout_version` is additive. Delta output costs
O(new/replaced rows) per input and avoids quadratic output as history grows.
Plain `--report-jsonl` and `--report-jsonl=full` keep the
O(cumulative document) output cost per input, which can be quadratic over a
growing run: each line repeats every row so far, so its bytes are copied from
the spooled rows at every input even though nothing is rebuilt. The memory rows
(`test_native_live_report_memory` and `test_native_live_report_memory_budgeted`,
`report_memory` in tests/test_native_live_report_cli.cpp) run the default
cumulative stream with the default ratio interval and pass
`--native-event-retention window`. Their sizes are
`PINEFORGE_REPORT_MEMORY_SIZES` (a comma separated list, strictly ascending,
at least two; default 1,000, 10,000 and 30,000 inputs; Debug and sanitizer
builds set 1,000 and 10,000 in runner/CMakeLists.txt). The largest default
size is bounded by the bytes the row reads, which grow with the square of the
input count (2.67 GB of report lines at 10,000 inputs, measured; about 24 GB at
30,000 by that square); `PINEFORGE_REPORT_MEMORY_SIZES=1000,10000,100000` runs
the full-size proof. Measured on 2026-11-19 on a 128-core host, Release: in
three runs of this change's successive sources the memory row took 160 to 173 s
and the budgeted row 163 to 165 s at the default sizes; at 1,000, 10,000 and
100,000 inputs each row read 268.6 GB of report lines and took 4,577 s (memory)
and 4,455 s (budgeted), about 75 minutes, where the memory row of the 1.13.0
sources, at those same sizes, took about 6,100 s.
Every size runs to
completion: no size is omitted and no wait has a deadline (CTest `TIMEOUT 0`).
A row fails when the peak RSS at the largest size exceeds the peak at the size
before it by more than a fixed 8 MiB (32 MiB under the address sanitizer),
with no per-input term, or when the runner's own processor time per byte of
cumulative output at the largest size exceeds four times that at the size
before it plus 1 ns (`largest_cost <= 4*previous_cost + 1`). Both compare two
sizes measured by the same build. These are the test's bounds, not
measured baselines. On Linux for ARM the peak is printed and not compared. The
time check catches work per output byte that grows
with the input count, for example a step that is quadratic in the cursor on
top of the output. It does not catch a walk of the retained rows that is
linear in the cursor at every input: the default exact ratios already walk the
whole curve at every input and each cumulative line is linear in the cursor
too, so such a walk keeps the time per output byte constant.
Array suffix replacement assumes at most one provisional trailing element for
equity points and broker hashes. The runner never enables tracing and refuses
nonempty `trace`: traces can contain several records per bucket, so enabling
them would require replacing the entire provisional bucket's trace suffix,
not just its last record. `trace_names` likewise has no active trace updates.
**Don't start a run only to read its report:** with an address in its line, what it hasn't sent yet
leaves then, at the price of that moment. A ledger of 1.16.0 or an earlier version doesn't go on with
2.0.0 or a later one at all: read its report with `report` of the version that made it. Ledgers from
before 1.2.0 hold none.
Stored report deltas are immutable and never change with webhook timing.
The deployment already binds strategy-library bytes, warmup bytes, effective
settings, symbol units, broker configuration and routing. Operational export
flags do not change it.

Every scalar and array of `pf_report_t` is exported under `report`, including
metrics, diagnostics, traces, equity points and broker hashes. Finite binary64
numbers use 17 significant digits; undefined and infinite values are the string
`NaN`, not omitted fields. For a C++ or C program `equity`
and `open_profit` are the last cumulative equity point. For a converted script
they value the account at the latest price, because its points stand at fills.
Both are null when there are no points.
`closed_trades` contains actual closed rows; `report.trades` also includes the
engine's hypothetical range-end rows (`open_at_end=1`). Those rows and their
range-end fees match a batch report at the same cursor; they never enqueue
order actions or close the running position.

Confirmed-bar qualification compares every report field and physical action
against `run_backtest_full` with identical warmup, complete script buckets,
settings and symbol units. Tick tapes need the same ticks for replay equality;
tick-versus-OHLC fill paths are not interchangeable. On closed bars a Pine
strategy gets whole chart bars only, so no report holds a part of one. With
[finer bars](#finer-bars) an input that doesn't end a chart bar leaves the
report's figures as they were, but for a chart of several days: there an open
position is valued at every finer bar. No report field is silently excluded from
the confirmed-bar E2E comparison.

## Service operation

**If a service starts your run (systemd, Docker with `--restart`, a loop of your own), let it only go on with a run, never begin one.** And only if your program waits for a missing number and leaves out one that it has had (or reads the orders from the ledger with `actions` and keeps the last number): behind a crash whatever was on its way to an address leaves once more, by itself. The service types your line again behind every end, and nobody reads the screen. If the ledger isn't there then, the program makes a new one. With an address every order since the end of your history leaves once more. Or, if your feed hands in only what comes from now on, the numbers begin at 1 again, and a program that leaves out the numbers that it has had, or reads `actions` only behind its last one, misses new orders, and nothing says so.

- Keep the ledger and the files beside it (its name with `-wal`, `-shm` and `.state` behind it), the history file, the strategy, what your feed keeps (`trades.csv` in lesson 7, the folder behind `--state-dir` with `pineforge-feed`), and the file in which your own program keeps the numbers that it has had, in a folder of the computer: not inside a container (hand the folder in with `-v`), and not in a folder that is emptied at a stop or a restart, such as `/run` or `/tmp`. Never move or copy the ledger without the files beside it: its newest orders can stand in `-wal` alone, above all behind a crash.
- Begin by hand, by the steps of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810). Then put these three lines into the script that the service runs with `bash`, in front of the one that starts the run, and let that one be the last of the script. Write what stands behind `--ledger` in your line in place of `orders.sqlite3`, with its folder if your line has one, and in place of `pineforge-live` whatever you start it with (in a copy of lesson 7's `stream.sh` they take the place of its first four lines, which begin a new ledger if there is none; to begin anew by hand you need the first form again):

  ```bash
  set -o pipefail
  had=$(pineforge-live report --ledger orders.sqlite3 | grep -o '"input_cursor":[0-9]*' | cut -d: -f2)
  [ -n "$had" ] || { echo 'the ledger gives no answer, nothing started: the line above says why. If its file or its -wal is missing or empty, find it, or begin anew: steps 3 and 5 of https://github.com/pineforge-4pass/pineforge-engine/issues/1810' >&2; exit 1; }
  ```

  **The first line is for a feed and a run in one line with a pipe between them:** without it the service sees only the run's end, which is 0 when the feed has given up. With `Restart=on-failure` it then starts nothing again, it tells nobody, and your position stays open. The other two ask the ledger itself, for its file alone proves nothing: in a young run all of it can still stand in `-wal`. If only its newest part is missing, they don't notice it: the run goes on from an older place, and what came behind that leaves once more, under the old numbers. An older copy does answer, too, and a computer that comes back from a backup or a snapshot brings one along: every order since then would leave once more. Don't let the service start there, but begin anew by steps 3 and 5. (Put a ledger back only while the service is stopped, with all the files beside it: type `systemctl stop` with your unit's name first, for with the `RestartSec=5` of the next point it tries again every five seconds, also on a ledger that is only half there. Then type `systemctl start`.)
- **A unit of systemd: write `RestartSec=5` beside `Restart=always` or `Restart=on-failure`.** Without it systemd waits a tenth of a second and gives up for good after five quick ends (`Start request repeated too quickly`); nobody tells you. In our test it was enough that the price source was away for half a minute: the source came back, the run didn't, and the position stayed open. With the five seconds the run was back five seconds behind its source. **It comes back like that behind hours as well: your feed hands in what came in between, and every order of that time leaves at once, late, without a question to you. If that would be too late for you, leave both lines out, and have something wake you when the run has ended** (the loop with a bell in [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)). **Is your service on already? Add the line, or take `Restart=` out, and type `systemctl daemon-reload`: the run goes on meanwhile.** Has systemd given up already? Decide first, by step 6 of the list: only if you go on with this run, type `systemctl start` with your unit's name. (Both with `--user` if it is a unit of your own.)
- **A unit of your own (`systemctl --user`) ends when you log out, also when your last ssh window closes, and your position stays open.** In our test the run was gone ten seconds later; at the next login it came back by itself, and then every order of the time in between leaves at once, late. `loginctl enable-linger`, typed once, keeps it on without you; on some computers it asks for an administrator's password. Look whether it holds: `loginctl show-user "$USER" -p Linger` has to say `Linger=yes`. **That holds for units only: your own program, if you have started it in an ssh window, ends with that window, the run goes on, and each order that finds nobody there is given up after three tries. So make it a unit as well, and write the folder in which it has run so far behind `WorkingDirectory=`: there lie the numbers that it has had.** In another folder it knows none of them: it says yes to the new orders, waits for number 1 and deals nothing. Has that happened, if only for one order? Then the right folder alone doesn't help any more, for the run counts that order as delivered and doesn't send it again, and every later one waits for it, exits too: begin anew, by steps 3 and 5 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810). With `Linger=yes` the run also starts by itself when the computer comes up, before anybody has logged in: read the point "The service doesn't ask you" below first.
- **Have you begun a run anew, by steps 3 and 5? Write its line into this script while it still goes on: the new ledger's name in both places, in the three lines above and behind `--ledger`, the new history file, your feed's new folder, and the address's new ending. Write each file and folder with its whole path (inside a container the path that it has there, and behind `-v` the new folder), and let a `cd` at the script's beginning lead into the new folder, for a service starts where the old run lay. Only then end it, and switch the service on again. A unit of systemd: `systemctl enable --now` with its name. Docker's own restart, only if the new run lies in the very folder that the container has (`-v`), and the container begins with this script: `docker update --restart=always`, then `docker start`, both with the container's name, for the first of the two alone starts nothing. Does the new run lie in another folder, does the line stand in the `docker run` itself, or the script in an image of your own? Don't switch that container on again, for it keeps the old folder and the old line for good: begin a new one with the new line and the new folder behind `-v`, out of an image built anew if the script lies in one, under another name.** With the old line the service goes on with the old run: the new one's position has nobody who closes it, or its orders leave a second time. (Does the line stand in the unit itself? Then `systemctl start` alone can take the old one out of systemd's memory; `enable --now` takes the new one.) So look, once the service runs: `pineforge-live report --ledger <the NEW ledger> | grep -o '"input_cursor":[0-9]*'`, typed twice in the folder in which you have begun the run by hand, two minutes apart (with longer bars: behind the end of the next one), has to show a number that grows, as long as your market trades. If it stands still, stop the service: it starts nothing, or another line, and that one can have sent orders already. Then look into your account, and begin anew by steps 3 and 5.
- `$had` says how far the run has come: write `--from-input "$had"` into the line that starts the run, and hand in what came in between, as [lesson 7](https://github.com/pineforge-4pass/pineforge-engine/blob/main/docs/pages/lessons.md#lesson-7-a-stream-of-your-own-lesson_own_stream) does. (A feed that hands in everything from its beginning at each start, such as a whole file, or an address behind `--feed-url` that begins with `http`, goes without it: the program leaves out what it has had.) Don't let the script fetch the history anew.
- **The service doesn't ask you: behind a long stop every order of the time in between leaves by itself, at the price of that moment.** If that would be too late for you, don't let it start by itself when the computer comes up, but decide first, by step 6 of the list. **And before you change your account by hand while the run is down, as by closing a position, stop the service, and begin anew by steps 3 and 5 afterwards:** the run doesn't know of it, and its exit leaves all the same. **With Docker look at `docker ps` behind each stop of the service:** a container can outlive its unit of systemd and goes on sending, also beside the run that you begin anew, and then each order leaves twice. `docker stop` with the name in the last column ends it.
- **Was the computer or the line off for a while, and does your feed hand in only what comes from now on? Then a run by finished bars ends by itself, at every start again (`the first missing bar opens at ...`), until it gets the bars that are missing. Until then your open position stands alone: the run sends no exit, and no stop either (only one that lies at your broker already still works). A run by single trades ends in the same way if `seq` is the exchange's own number of the trade, or if your feed begins to count at 1 again (`tick sequence gap or regression`).** If your feed counts on by itself, such a run goes on without a word: its averages run over the hole, and a stop that the price has passed in that time doesn't leave if the price has come back since, so the position stays open. Look into your account first. Then decide, by step 6 of [the list](https://github.com/pineforge-4pass/pineforge-engine/issues/1810): either hand in what is missing, in front of what is new (by single trades each `seq` one higher than the one before, from the last one that the run has had; then the orders of that time leave, all at one moment, at today's price, also the exit of a stop that was passed meanwhile, though the price may have come back), or begin anew by steps 3 and 5. **Don't hand it in if your account has changed meanwhile, by your own hand or by a stop at your broker: the run doesn't know of it and sends its exit all the same, so begin anew. Nor if a run by single trades has had newer prices already: it refuses older ones and ends; let it go on as it is, or begin anew.**
- Let your own program be up before the run is, also when the computer comes up: an order that finds nobody there is given up after three tries, some seconds later. It doesn't leave again by itself, and a program that waits for its number waits for good (what helps stands in the list under "Orders that leave at one moment, in their order").

**This command sends orders from closed bars, so with `pineforge-live` 2.0.0 and 2.0.2 a market order
leaves one chart bar late. For real orders hand in single trades and write `--mode ticks`, as the top
of this page says.**

```sh
pineforge-live run --strategy strategy.so --warmup history-15m.csv --script-tf 15 \
  --symbol EXCHANGE:SYMBOL --mode bars --feed - --ledger orders.sqlite3 \
  --webhook-url https://receiver.example/order-actions \
  --status-file status.json --status-interval 1 --control-dir control \
  --feed-idle-timeout 1200 --feed-message-timeout 15 --checkpoint-interval 1024
pineforge-live probe --status-file status.json --max-age 3
pineforge-live probe --status-file status.json --max-age 3 --ready
```

The feed comes in on stdin here. `--feed-idle-timeout` has to be longer than the longest time
between two messages, or the run stops with an error: 1200 seconds fit a bar every 15 minutes
from a market that never closes. For a market that closes, leave the option out. Call the two
probes from another terminal while the run goes on.

**If your line has `--max-ledger-bytes`, as this command had until 30 December 2026, take it out at
the next stop, before the ledger is full, and go on by step 6 of
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810).**
With it the run ends by itself when its ledger has grown to that size, with its position open, and a
new start doesn't help: it ends so again, at once or a little later. How large the ledger is now you see by its files: `orders.sqlite3` and
the two beside it, `orders.sqlite3-wal` and `orders.sqlite3-shm`, together. One trade takes about 1.9 kB with a small script, so with ten trades a
second 1 GB is full after some 16 hours. The same line without the option goes on with the same
ledger. Without it the ledger grows as long as the run goes on, at that pace some 1.6 GB a day: keep
room for it on the disk, for a full one ends the run as well.

- `--status-file PATH` enables private atomic JSON replacement, coalesced to at
  most once per `--status-interval S` seconds (default 1, integer 1..300),
  with immediate publication on lifecycle/readiness changes and exit. Commits
  update the next interval's metrics; neither the file nor its directory is
  fsynced. The ledger remains the durable authority. Its schema is
  `pineforge-live-status/v1`. Use a distinct path in an existing writable
  directory; it cannot alias the ledger, lock, WAL/SHM or an input artifact.
  Publication starts after strategy/warmup validation and ledger ownership.
  A status publication I/O failure is fatal with a clear message and exit 1;
  the active committed input remains durable. Continuing with a stale health
  file would mislead a supervisor, so publication failure does not degrade
  silently to readiness-only failure.
- `liveness.control_loop_heartbeat_ms` advances only when the control loop
  progresses; a periodic writer updates `written_at_ms` but cannot conceal a
  stalled computation or commit. `liveness.alive` becomes false on exit.
  `ready` requires validated strategy/warmup, recovered ledger, verified source
  prefix, no unhealed input gap and storage below budget. A prefix conflict,
  source gap or fatal input error fails closed; no gap healing is invented.
  `no_unhealed_input_gap` becomes false for an input sequence gap or an
  off-cadence confirmed bar,
  not for unrelated malformed input, delivery or timeout failures.
- Metrics are `committed_input`, `last_seq` (tick sequence, null for bars),
  `source_timestamp_ms`, `source_lag_ms` (wall-clock lag from the latest
  committed source time), `feed_idle_ms` (milliseconds since the last byte or control frame from the feed;
  null before the first; not data freshness, which `source_lag_ms` and `committed_input` show), `queue_bytes`, `ledger_bytes`, `report_cursor`,
  `control_errors` (ignored control entries and directory-error transitions this run) and
  per-target `pending_count` / `oldest_age_ms`. Queue bytes cover the buffered
  stdin/WebSocket fragment and bounded delivery queue; engine state and finite feed
  snapshots are not queue bytes. Pending includes failed and never-completed
  routed actions, not journal-only actions; age is null for legacy rows with
  no known creation/attempt time. No secrets, URLs or receiver response text
  are written to this status file. Metrics are sampled at the status interval, not on every control-loop heartbeat.
  `metrics.ledger_storage` adds the advisory [disk observations](#ledger-disk-observations).
  Each ignored request is counted once while its file is there. A directory failure is counted
  again if it recurs after a successful poll; removing an acknowledgement during
  directory enumeration can cause a transient `directory_io_failure` that heals
  on the next poll. A request rejected with `accept_failure` is visible in its
  acknowledgement, but is not logged or included in `control_errors`; submitters
  must inspect the acknowledgement rather than rely on the health counter alone.
- `checkpoint_diagnostic` is null or the latest checkpoint failure this run,
  with `code`, `cursor` and a sanitized `message`. Startup verification failures
  and optional checkpoint build/write failures are also logged on stderr.
  The field persists through recovery, running and stopped status, including
  after a later successful checkpoint; it does not itself remove readiness.
  Its `count` field counts optional checkpoint preparation/write failures this
  run (zero for a checkpoint verification failure). The additive `reason` is
  `budget` for a refused checkpoint admission, `build` for preparation or
  allocation failure, or `io` for database setup/write failure.
  `reason` names the most recent failure, while `budget_count`, `build_count`
  and `io_count` are cumulative since the ledger was opened and `count` is their
  sum. Verification failures have null `reason`
  and zero reason counts. The status file and stderr use the same diagnostic
  JSON fields.
- `probe --status-file PATH --max-age S [--ready]` exits 0 only for a valid,
  alive control-loop heartbeat no older than S seconds (integer 1..86400).
  Add `--ready` to also require readiness. Missing, malformed, future-dated,
  stale, stopped or unready status exits 1. It opens no listener.
- `--feed-idle-timeout S` and `--feed-message-timeout S`: integer seconds.
  Stdin and network feeds default to 0 (no deadline); positive values have no upper cap.
  Network seconds must fit milliseconds in a `long`; local files retain defaults of 15 and the 1..300 rule, refusing 0.
  Stdin idle excludes consume time; a nonzero message timeout bounds a partial line from its first byte or the end of the preceding consume pass.
  WebSocket idle resets on text or PING/PONG; assembly runs from the first text fragment through the final fragment.
  Control frames never extend assembly; zero idle/message deadlines are independent of the connection/subscription timeout.
  HTTP idle limits lack of response-body progress; its message timeout bounds the entire finite snapshot, including connection.
  `--feed-connect-timeout S` (network feeds, integer seconds, default 0) bounds the TCP/TLS connect; 0 sets the connect option to the largest value libcurl accepts, so the runner adds no connect bound and connecting ends only on a system or peer failure unless a nonzero `--feed-message-timeout` ends it sooner (that total timeout covers connecting). Files and stdin ignore a well-formed value; malformed values are refused for every feed kind.
  The engine only reports arrival age; the consumer owns freshness. Local files are finite and have no idle deadline.
  These flags do not change webhook delivery timeouts or deployment identity.
- SIGTERM/SIGINT stop intake. An already-started atomic message finishes or
  rolls back; incomplete transport messages are not committed. Cursor,
  actions and report remain in the same transaction. The delivery drain is
  bounded by one configured `delivery.total_timeout_ms` across all targets,
  without new retries. A signal cancels in-flight requests promptly rather than
  recording a synthetic timeout/failure; unfinished attempts remain unsent for
  restart. Storage/fatal-error drains may use the full bound, then disconnect.
  An interrupted request may have been
  accepted by its receiver; restart uses the same delivery ID. Receiver
  idempotency remains mandatory. Signal during recovery stops before intake.
  Cancellation also discards unrecorded completions queued in the result ring,
  a result just taken by the delivery worker, and unprocessed results in the
  batch returned by the curl owner's last transport poll when the stop is
  observed before they are recorded. Up to 256 results can be abandoned in
  total. Even an HTTP 2xx among those results can therefore leave an unfinished
  ledger attempt. The next run sends that action again with the same
  `Idempotency-Key`; the receiver must deduplicate it. The ledger never records
  a synthetic completion for the abandoned attempt.
- Run/offline-redelivery exits: **0** normal completion or graceful signal
  stop; **1** fatal initialization, input, storage-I/O or internal failure;
  **2** offline redelivery with selected failed/pending actions; **3** run or
  offline redelivery stopped at its storage budget. `actions --follow` retains
  exit 130 on a signal. A supervisor's grace period must allow message computation/commit
  (plus, after a fatal error or a storage-budget stop, the delivery drain); there is no claim that arbitrary strategy code is
  interruptible. Container liveness probes can detect a stalled control loop.
- `--max-ledger-bytes N` budgets database + WAL + SHM bytes (0 disables it;
  default 0; integer 0..INT64_MAX). Service mode (`--status-file`) also retains
  the unlimited default in this release: it does not require a budget.
  A build with `service_requires_ledger_budget` set to true requires one, unless
  `--ledger-unbounded` is given; a positive budget still applies with that option.
  With a finite budget, SQL changes stay in SQLite's page cache until admission
  immediately before COMMIT. The runner reserves each accounted page once,
  plus WAL, checkpoint and SHM overhead. It releases unreferenced clean pages
  before counting this ledger's resident pages, so cache history and unrelated
  SQLite allocations do not change a repeated write's reservation.
  Insufficient space rolls back the whole transaction before database/WAL
  growth, carries `used`,
  `requested` and `limit` in a typed `scratch_capacity_exceeded` failure
  (`resource: layout` names the ledger budget here), removes
  readiness and exits 3. Earlier committed inputs, actions and reports stay
  intact. Delivery is cancelled on an admission refusal; unfinished attempts
  remain recoverable. The existing post-growth check and
  `storage_below_budget` readiness field remain in use. An actual I/O failure
  exits 1. Initialization and migrations also need admission space; a refusal
  there can precede status publication. No automatic pruning or report
  retention policy is applied.
- `--checkpoint-interval K` writes cumulative report checkpoints at K, 2K, 4K,
  ... committed inputs. K is the first/base interval, must be positive and
  defaults to 1024. Checkpoints are report recovery aids; they do not serialize
  or restore strategy state. Startup and recovery checkpoint writes use the
  same admission; opening files already over a finite budget refuses before
  any checkpoint is attempted. With `--native-event-retention window` on a module that has the engine layout stamp, a
  checkpoint above 1 MiB is admitted whole
  (its byte size, with the same margin as an input's payload) before its first
  write and is then written in pieces with SQLite's page spilling enabled for
  that one transaction, so under a finite budget it does not stay in memory
  until COMMIT either.
- `--native-event-retention window|commands|full` (with `--native-config`
  only; opt-in) chooses what the stream keeps of the kernel's event record
  for `native_events()` when the module has the current engine layout stamp.
  If the stamp is missing or zero, the runner warns once and keeps the whole
  event record and TEXT checkpoint storage. Without the option the runner
  keeps the record the configuration declares (the whole record for the v1
  configuration), as 1.13.0 did, and nothing is counted as dropped. Pass
  `--native-event-retention window` to keep memory bounded: `window` keeps
  the commands a host has not yet acknowledged and no driver point or account
  row, flat in the input count, so a host that polls without acknowledging
  reads less. `commands` keeps the whole command journal and every account
  row; `full` keeps every event of the run. Both grow with the inputs
  processed. Every event a narrower retention lets go unread is counted per
  kind by `native_events_dropped`. The choice changes no decision, report
  byte, run spec digest or state hash. `window` also writes a report
  checkpoint payload above 1 MiB in pieces and stores it as a BLOB, with the
  same bytes (above); `commands`, `full` and no option store it as TEXT. A first
  report above 1 MiB is a BLOB with every choice, and so is each checkpoint
  above 1 MiB over it.
- `--memory-plan` prints the memory that this run needs, as one line of JSON,
  and starts nothing. No ledger is opened or made. With
  [finer bars](#finer-bars) it counts each of them as a chart bar, so its numbers
  are upper bounds.
- `--process-memory-limit BYTES|auto` holds the whole process to a limit for as
  long as it runs. `auto` takes the run's own number, `total_bytes` of the plan.
  `PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES` says the same, and the option wins. A
  limit below `minimum_bytes` is refused before a ledger is made. What a script
  keeps beyond the limit goes to a file without a name in the folder of the work
  files (`TMPDIR`, else `/tmp`), and the run goes on. Where that folder is no disk,
  the file lies in `/var/tmp` or beside the ledger. It leaves 64 MiB of that disk
  free. When the limit is used up and the disk has no more room for the file, the
  run ends with exit status 1 and names the option to raise. Started again with a
  larger limit, it goes on from its ledger; with
  real orders read step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
  first. The limit includes
  `--native-event-retention window`. It refuses `commands` and `full`, because
  these grow with the inputs. The folder of the ledger has to lie on a disk.
  The parts of the number and the rules are in the
  [memory guide](../docs/pages/memory-management.md#memory_live).

Headroom is approximately twice the accounted SQLite page bytes, plus any
earlier WAL pages still owed to the main file, at most one sector of frame
padding per WAL/checkpoint allowance, and SHM region rounding. For a 32-page
bound, no earlier checkpoint debt, a WAL-index bound of 64 KiB and an existing
32 KiB SHM file, the next write needs **428,320 bytes at 4 KiB pages** or
**4,359,760 bytes at 64 KiB pages**, beyond current usage. A 2 MiB resident-page
bound needs **4,383,520 / 4,359,760 bytes**, respectively, under the same
conditions. These numbers come from the
[reservation formula](../docs/live-ledger-budget.md). The exact minimum budget
for a write is `used + requested`; re-evaluating admission against unchanged
ledger files retains that reservation and the exact limit admits the write.
Physical growth can be less than the reservation. The minimum varies with the
transaction and checkpoint debt. The production-default checkpoint row shows
that the observed request belongs to the contract's allowed set, is no larger
than the logical-page (FULL) request, and admits at `used + request` with growth
at most `request`; it does not pin the estimator to the resident-page count.
**64 MB (64,000,000 bytes)** is a workable
fresh-ledger budget for short ordinary inputs at both page sizes; the test
covers initialization and 1/10/100-action inputs. Large payloads and history
need additional space.
Auto-vacuum or unavailable cache observation uses the whole logical page
count as the bound; the accounting guide states the larger headroom and the
finite-budget migration rule.

### Live redelivery control files

Run with `--control-dir PATH`, a directory created with mode 0700 or already
private and owned by the runner user. Use one directory per deployment.

**Only for a receiver that waits for a missing number and leaves out one of the run that it has had
already:** the command sends each order once more that got no answer in time, also one that has
arrived. For any other receiver, and when you have dealt a missing order by hand,
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) says what to do, under
"Orders that leave at one moment, in their order". Only if yours is of the first kind, submit
without stopping the runner:

```sh
pineforge-live redeliver --ledger orders.sqlite3 --deployment DEPLOYMENT \
  --target default --failed-only --from N --control-dir control
```

`N` is the place of the first order that is to leave again in the list of
`pineforge-live actions --ledger orders.sqlite3 --after 0`, 1 for the first line; every failed one
behind it leaves with it. **Without `--from` every failed order since the run began leaves, also
those that you have settled by hand.**

`DEPLOYMENT` is the value of `deployment` in the status file, in every action and in the last
line that a run prints. `default` is the name of the target that `--webhook-url` gives. A run
without a webhook has no target, and the command refuses it.

The command atomically creates a request, prints `queued: true` and its
`request_id`, and exits 0; this is submission, not successful delivery. It
requires an existing private directory and a running owner of the ledger;
it never creates a missing submission directory and reports
`control directory does not exist` for a missing path. It needs no signing
secrets and adds no network listener. The running delivery
worker polls at 100 ms while not draining, validates the deployment and target,
pins the selected committed range/failure state, and writes
`REQUEST_ID.ack.json` with `accepted`, `selected` and a sanitized `reason`.
The accepted request and
every attempt's `request_id` are durable append-only audit rows. Check delivery
results with `status` or the ledger, not the acknowledgment. Computation does
not wait for receiver HTTP responses; the in-memory delivery queue is capped
at 256 actions / 8 MiB across targets, with excess kept in SQLite.

Requests are `REQUEST_ID.request.json`, where the ID is 64 lowercase hex
characters. Canonical request fields are `schema_version:
"pineforge-redelivery-request/v1"`, `deployment`, `request_id`, `target`,
`from` (global action ordinal, default 1, 1..INT64_MAX) and `failed_only`
(boolean). Unknown fields and wrong types/identity receive a sanitized rejection.
Unreadable files, symlinks, nonregular entries, oversized (>16 KiB) or partial
JSON files are skipped and left intact. Each bad entry is remembered while its file
is there, counted in status `control_errors` and logged once without file contents.
Directory failures are counted and logged on each error transition, including
a recurrence after recovery. A transient accept/storage failure receives
`accepted: false, reason: "accept_failure"`; retry with a new ID after repairing
the cause. An acknowledgement write failure leaves the request intact and is
counted/logged. These errors never kill the delivery worker
or computation; repair/remove the entry and use a new request ID. Always publish
requests atomically, never by writing the final filename in place.
The same accepted ID/selection is idempotent; conflicting reuse is rejected.
On restart accepted requests resume only unfinished attempts, always with the
same immutable `delivery_id`; completed attempts, including failures, require
a new request to resend again. At most 256 owned regular acknowledgments are
retained; the oldest are removed during polling. Durable audit stays in SQLite,
not the acknowledgment files. The control directory is outside the
ledger budget. Without `--control-dir`, `redeliver` remains offline, reads only
the selected target's secret and refuses while the runner holds the lock.
Offline redelivery accepts `--max-ledger-bytes N` (default 0, unlimited);
attempts and results use the same admission as `run`. Live submissions use the
running owner's budget.

The additive ledger tables/columns are migrated while holding its writer lock.
Delivery counts and oldest-pending indexes are rebuilt once from the existing
rows and verified in that migration transaction. Later delivery and status work
uses the summaries and indexes; status visits targets rather than historical
actions or attempts. Counters update in the same transaction as their source
rows, including failed redelivery and legacy acknowledgements.
Permanent summary storage adds one `delivery_state` row per action and up to
three partial-index entries for pending, unsent and oldest-pending lookup.
The row and oldest index copy the target name. `delivery_targets` adds one
row, a primary-key index entry and an eligible pending-index entry per distinct
target, shared by its actions. These grow alongside the original action and
attempt history; there is no pruning.
The migration goes one way: runner versions from before it cannot open the ledger
afterwards. Strategy/deployment identity and historical action payload bytes
remain unchanged. **A copy of a ledger is for reading only:** a run that goes on from an older copy
sends every order since then once more, under its old number. Make a copy only while the run is
stopped, with the files beside the ledger (its name with `-wal`, `-shm` and `.state` behind it).

## Ready programs

From 2.0.0 a release carries this runner ready built for Linux on x86_64 and arm64,
together with [`pineforge-feed`](https://github.com/pineforge-4pass/pineforge-data/tree/main/native/feed),
which fetches an exchange's public prices and writes them in the [feed format](#feed-format).
You need no compiler:

```sh
V=2.0.2           # the release you want
P=linux-x86_64    # or linux-aarch64
A=pineforge-live-v$V-$P
curl -LO https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$V/$A.tar.gz
curl -LO https://github.com/pineforge-4pass/pineforge-engine/releases/download/v$V/$A.tar.gz.sha256
sha256sum -c $A.tar.gz.sha256
tar -xzf $A.tar.gz
$A/bin/pineforge-live --help
$A/bin/pineforge-feed --help
```

**Do your orders go to an address? Then take [the repaired program for 2.0.2](https://github.com/pineforge-4pass/pineforge-engine/releases/tag/live-2.0.2-repaired) in place of this one:**
its `redeliver` leaves out every order that your program has answered with a yes, and at its end and at each start it names the others and says what to do with them.

The `README.md` in the archive has the three commands that lead from the first price to
the orders. Your strategy is compiled by [the ready image](../docker/README.md#two-phase-run);
[lesson 6](../docs/pages/lessons.md#lesson_live) has the command.
[Live prices with play money](#live-prices-with-play-money) explains such commands one by one:
`build-feed/pineforge-feed` and `build-live/bin/pineforge-live` are these two programs there, and
your own strategy stands in for the example.

The programs need glibc 2.35 or newer (Ubuntu 22.04, Debian 12 and later) and the
certificates in `/etc/ssl/certs/ca-certificates.crt` (package `ca-certificates`); curl,
OpenSSL and SQLite are inside. A strategy that the image compiled can need a system as new
as the image, which is Debian 13. On an older one start `pineforge-live` inside the image, as
that lesson does. A receiver on the same computer is reached from there only with `--network host`:
the lesson has the line. When a release lacks these files, its notes say so.

## Build

To build the runner yourself instead of taking the [ready programs](#ready-programs):

```sh
sudo apt-get update
sudo apt-get install -y g++ cmake ninja-build curl xz-utils libeigen3-dev libsqlite3-dev \
  libssl-dev zlib1g-dev tzdata
bash scripts/build_live_curl.sh build-native-deps 4
cmake -S . -B build-live \
  -DCMAKE_BUILD_TYPE=Release \
  -DPINEFORGE_BUILD_TESTS=OFF \
  -DPINEFORGE_BUILD_LIVE_RUNNER=ON \
  -DCURL_DIR="$PWD/build-native-deps/curl-install/lib/cmake/CURL"
cmake --build build-live -j 4
```

The packages have these names on Debian and Ubuntu. The script builds libcurl 8.14.1 with
WebSockets from its release archive, whose SHA-256 it checks. If your system's libcurl is new
enough, leave out the script and `-DCURL_DIR`.

The engine's own tests are more than two thousand further programs. For them configure with
`-DPINEFORGE_BUILD_TESTS=ON`, build again and call
`ctest --test-dir build-live --output-on-failure`.

`PINEFORGE_BUILD_LIVE_RUNNER` is **OFF** by default. Core-only engine users gain no SQLite,
networking or cryptography dependencies. The optional runner requires
SQLite3, libcurl 8.14.1+ and OpenSSL Crypto. Older curl versions are refused
at configure time, including for a runner intended only for file/HTTP feeds.
Core-only engine builds remain unaffected. WebSockets additionally require a
libcurl build with the `ws`/`wss` protocols enabled; some system curl builds
omit them even when the version is recent. Such a build refuses WebSocket
input explicitly, before opening or binding the ledger. A WebSocket startup
check also refuses a runtime libcurl older than 8.14.1, even if the runner was
built with newer headers. File/HTTP feeds do not use this WebSocket runtime
check.

The floor is necessary for reliable fragmented-message finality. Curl 8.13.0
first corrected FIN/CONT reporting: [curl's release notes](https://curl.se/ch/8.13.0.html) list
“ws: corrected curlws_cont to reflect its documented purpose”
([`fa3d1e7`](https://github.com/curl/curl/commit/fa3d1e7d43bf0e4f589aeae73715348645318a83))
and “ws: fix and extend CURLWS_CONT handling”
([`3588df9`](https://github.com/curl/curl/commit/3588df9478d7c27046b34cdb510728a26bedabc7)).
Older versions can report an unfinished FIN=0 text frame as complete. However,
8.13.0 and 8.14.0 still lose fragmentation state around control frames and
accept a new text message before the unfinished one terminates. Curl 8.14.1
(June 4, 2025) qualifies both cases: its [release notes](https://curl.se/ch/8.14.1.html)
include “ws: tests and fixes”
([`d3594be`](https://github.com/curl/curl/commit/d3594be6531df3d5eafcdd09f84ad9dee1777028)),
which preserves state across interleaved ping/pong and rejects invalid
fragment sequences. In 8.14.1+, `CURLWS_CONT` reflects a non-final data frame, consistently across
all chunks of that frame; `bytesleft == 0` alone proves only the end of a
frame, not the end of a message. The runner checks ordered chunks and stable
frame flags, and delivers text only after the entire final frame arrives
(`bytesleft == 0` and no `CURLWS_CONT`). libcurl's public metadata exposes no
separate raw FIN bit, so assembly cannot repair unreliable older metadata.

Set `CURL_DIR` to a curl CMake package when using a custom
build; its imported target must include any transitive static dependencies.
The executable targets POSIX macOS/Linux. Python is used only by optional
integration tests (`tests/native_live_e2e.py`, `tests/native_live_startup_e2e.py`,
`tests/native_live_websocket_e2e.py`),
never by the running executable.

For sanitizer verification, use a WebSocket-enabled curl meeting the version
floor above while `runner/transport.cpp` exists, and run:

```sh
python3 scripts/ci_verify.py live-sanitizers --jobs 4 \
  --curl-dir /path/to/curl/lib/cmake/CURL
```

This enables ASan and UBSan for every target declared by the runner build,
including main, startup, store, examples, strategy test modules and transport
while it exists. No global compiler flags are necessary. Compile-command
coverage is checked before building; all runner CTest rows and Python E2Es
run with strict ASan/UBSan settings (including Linux leak detection).
While `runner/transport.cpp` exists, WebSocket support and its CTest row are
mandatory, with a default floor of 21 runner rows. If transport is removed,
the automatic WebSocket requirement and row pin go away and the floor becomes
20; an explicit `--require-websocket` still requires the WebSocket test.
No runner row may skip in either state. This focused profile supplements,
rather than replaces, engine-wide sanitizer verification.

The build includes `build-live/lib/native-live-example.so`, a hand-written
C++ example, `native-market-example.so`, and `native-selected-example.so`.
The platform's CMake module suffix may differ. A Pine/generated strategy's factory returns a
`pineforge::source::PineStrategyHost`-derived instance, exports `strategy_create/free` and the
input/override setters, and links the engine's C ABI object. See
[examples/strategy.cpp](examples/strategy.cpp). Codegen-generated libraries
already provide their strategy factory and setters; no codegen-specific live
strategy implementation is required.

## Live prices with play money

The program `pineforge-feed` reads public market prices and writes the events that this runner
takes. It needs no account and no key, and it sends no orders. It belongs to the repository
[pineforge-data](https://github.com/pineforge-4pass/pineforge-data/tree/main/native/feed), and
its page there says how to build it. The [ready programs](#ready-programs) have it, too. The
commands below find it at `build-feed/pineforge-feed`.

First say what to read. The feed program's page lists its venues and markets; `ticker` is the same
symbol with the venue's prefix, and `currency` is what it is quoted in:

```sh
venue=... market=spot symbol=... ticker=... currency=... mintick=0.01
```

The history comes first: closed bars of one minute up to the minute that has just begun.

```sh
start=$(date -u -d '2 days ago' +%Y-%m-%dT00:00:00Z)
now=$(date -u +%Y-%m-%dT%H:%M:00Z)
build-feed/pineforge-feed warmup --venue "$venue" --market "$market" --symbol "$symbol" \
  --start "$start" --end "$now" --output history-1m.csv
```

The live run goes on where the history ends:

```sh
build-feed/pineforge-feed run --venue "$venue" --market "$market" --symbol "$symbol" \
  --mode bars --state-dir feed-state --start "$now" |
  build-live/bin/pineforge-live run --strategy build-live/lib/native-live-example.so \
    --warmup history-1m.csv --script-tf 1 --mode bars --feed - --ledger play.sqlite3 \
    --symbol "$ticker" --syminfo type=crypto --syminfo currency="$currency" \
    --syminfo mintick="$mintick"
```

It names no webhook, so it sends nothing. Its orders fill in the run alone, and the ledger keeps
them. The example strategy buys once in every four bars and closes two bars later. It is a short
C++ program without two extensions that the converter writes into every strategy, so the run
begins with two warnings: `compiled strategy lacks execution capabilities` and `compiled strategy
lacks checked settings`. A third one, `symbol_facts_by_default`, names the facts of the market that
the command leaves out, with the values that the run takes. Put your own library behind
`--strategy`. For a chart of 15 minutes write `--input-tf 1 --script-tf 15`: the runner then makes
its bars out of the same minutes.

In another terminal the first command prints each order as it fills, and the second one the
trades, the profit and the equity so far:

```sh
build-live/bin/pineforge-live actions --ledger play.sqlite3 --after 0 --follow
build-live/bin/pineforge-live report --ledger play.sqlite3
```

Ctrl-C ends the live run, and the line of numbers that it ends with names `inputs_committed`. With that number
in both places of `N` the run goes on where it stopped. Everything else stays as it was, the file
`history-1m.csv` too:

```sh
build-feed/pineforge-feed run --venue "$venue" --market "$market" --symbol "$symbol" \
  --mode bars --state-dir feed-state --resume --output-from N |
  build-live/bin/pineforge-live run --strategy build-live/lib/native-live-example.so \
    --warmup history-1m.csv --script-tf 1 --mode bars --feed - --from-input N \
    --ledger play.sqlite3 --symbol "$ticker" --syminfo type=crypto \
    --syminfo currency="$currency" --syminfo mintick="$mintick"
```

A script that calculates on each trade needs `--mode ticks` in both programs. Its history has to
hold bars of the chart's own timeframe, so this file fits a chart of one minute.

## Warmup and feeds

Warmup is a user-provided CSV with exactly these columns and no quotation marks. For a market without
volume leave the `volume` cells empty, or the column out: the script reads na.
The file can have any size, and the engine takes up to 2,147,483,646 bars.
The illustrated `history-15m.csv` used by the examples has 15-minute chart bars:

```csv
timestamp,open,high,low,close,volume
0,100,102,99,101,4
900000,101,103,100,102,4
```

These examples use `--script-tf 15`, with omitted `--input-tf` also meaning
15 minutes. A different script clock requires matching warmup and confirmed
feed bars at that clock; the illustrated timestamps cannot be reused unchanged.

Pine strategies use **chart-timeframe input**: the strategy reads whole bars of
`--script-tf`, and without `--input-tf` the warmup and a feed of closed bars hold
these. With `--mode bars` both can hold [finer bars](#finer-bars) instead, for example
with `--input-tf 1 --script-tf 15`. In ticks mode `--input-tf` has to be the script
timeframe. Any other pair is refused before a ledger exists. One minute follows
the same rule as every other chart timeframe: a bar of the closed market is
refused in the warmup and in the feed, and the refusal names its timestamp.
One such bar can be right: some feeds send a closing print, one more trade or bar, stamped
at the close itself, such as 16:00. Say what the feed sends, not more and not less:

- `--syminfo closing_prints=last` if it sends one at the last close of each trading day alone.
- `--syminfo closing_prints=all` if it sends one in front of each break inside that day as
  well, such as noon or the end of a night.

`1` and `true` mean `last`, and `2` means `all`. On hours with a break `1` and `true` leave open
what the feed sends there, so the run doesn't start with them: it names the times at which
trading ends and asks for one of the two words. Only a feed of bars of a day or longer isn't
asked, because no print can come in it.

The runner then takes these prints in the warmup and in the feed, each as a bar of its own on
the chart. With `last` nothing waits for a print in front of a break: leave it out of the feed. If
one comes all the same, the first is named on the screen. If the history has one, the run doesn't
start, because a feed that sends them needs `all`. Without the setting the refusal of
a bar at a close names it. With `--mode ticks`, and on hours such as `1700-1700`, no refusal
comes: the run takes what is stamped at the close, and the warning `live_input_at_a_close`
names the first one.

**If you aren't sure about closing prints, leave every one out, of the feed and of the
history file, and don't set `closing_prints`.** With a feed of finished bars
`pineforge-live` then makes the trades of its backtest on every market and every chart that
we have played, charts of several days, of weeks and of months among them, but for the cases
in the next two paragraphs, if a night is written in front of its day, with a comma
(`1500-0500,0845-1345:23456`; for corn, wheat and soybeans see below), if the hours name the
weekdays, if the days off and the days with other hours are named one by one
(`session_holidays`, `session_corrections`), not by a list of all trading days, and if each
timeframe that the strategy requests is a multiple of the chart's.

**A chart with early and late bars where the regular hours begin or end inside one of its
bars,** such as 9:30 on a chart of an hour for a US share: the runner makes a requested day,
week or month from whole chart bars, a backtest from the finer ones. So its open and its
volume differ, at times its high or low, and its close where the regular hours end inside a
bar, as at 17:30 in Germany, or behind a half day. Nothing warns of it yet. Take a chart
whose bars begin and end with the regular hours, such as 5, 15 or 30 minutes, or the regular
hours alone.

**Corn, wheat and soybeans on a chart of several days, such as `2D`, `3D` or `5D`, that is
made of bars of days:** between November's and March's change of the clocks a bar that
begins on a Monday carries the time of Friday evening in a live run, where the backtest has
Sunday's. Prices and sizes are the same, but the list of trades has another time there, and
a strategy that reads the time or the weekday can trade otherwise. Hand in shorter bars,
such as 30 minutes, or leave the day numbers out on these charts: `1900-0745U0830-1320`.

**One advice for every market: name the weekdays,** such as `0930-1600:23456`,
`1500-0500,0845-1345:23456` or, for corn, wheat and soybeans, `1900-0745U0830-1320:23456`.
The market profiles name them for you, and only `24x7` has none. Without them a week's bar
comes to a live run with the next week's first row, and so does the bar of a month that ends
on a Saturday or a Sunday, and their orders go out that much later.

**Set `closing_prints` only if your feed sends these prints every day.** If it is set and a
print doesn't come, on one day or ever, the run waits for it: what ends with that close comes
one bar late, and the strategy can make other trades than its backtest, also if it requests an
hour on a 15-minute chart. While a live feed is silent the screen says that the print hasn't
come yet, two minutes behind the time at which it is due. A closing auction can take ten minutes
and more, so wait as long as the feed can still send it. If it sends none that day, add one
yourself before the next input comes: one more bar stamped at that close, with the last price
and volume 0. `pineforge-live` then goes on in time and makes the trades of a backtest over the
same rows. If the real one still comes behind it, leave it out: a second bar at the same close
stops the run. Where the day's last bars are missing as well, as on a thin share, first say a
`time` of the last one's opening, such as 15:55 with bars of 5 minutes, hand in that one bar
with the last price and volume 0, and then the print.
With the next input it is certain that the print didn't come, and the screen names
the first such close in the warning `closing_print_missing`.

Engine 2.0.0, which is in the images 2.0.0 and 2.0.1, needs a feed without any of these
prints: a strategy that requests larger timeframes can trade differently with them there than
in a backtest. With 2.0.2 leave them out, and don't set `closing_prints`, if a break inside the
trading day cuts a bar of your chart short, on a chart of weeks or months made of finer bars,
and on hours round the clock such as `1700-1700`.
What is left stands in [Backtest vs live](../docs/pages/streaming.md#backtest_vs_live).

A chart with early and late bars gets its whole day in `--session`, such as `0400-2000`, beside
its regular hours: the whole line stands below, "A US share with early and late bars". With the
regular hours alone in `--session` a warmup with such bars is refused, and so is such a bar in
the feed. If you chose no market profile, the refusal says what to do.

Chart warmup timestamps are Unix milliseconds, negative before 1970, aligned
and contiguous at the input clock on the configured session calendar.
As over history, a price is any finite number, zero and below included, and a
volume is nonnegative or missing. (A hand-written strategy takes such prices
and bars without volume if its run spec sets `BatchStructuralBars`.) Provide at
least one complete chart bar. Confirmed feeds must deliver actual OHLCV bars of
the input timeframe, labelled at their session-aware opening times; relabelling
one-minute prices is not aggregation. `tools/aggregate_feed.cpp` is a UTC/24x7 corpus
tool, not a session-aware live feed adapter.

The market's calendar, its session and timezone, says where each bar of the
chart, and of a finer input, begins and ends: for every period of seconds, minutes,
days, weeks or months, in bars and in ticks mode, across a change of the clock, a
break at noon, a weekend and a new year. A live run asks it for the bar that comes
next and checks the bar that came. Nothing is checked ahead of time, so a live run
starts wherever a run over history starts. A period need not divide the day:

- On `0930-1130,1300-1500`, 60-minute bars open at 09:30, 10:30, 13:00 and 14:00,
  45-minute bars at 09:30, 10:15, 11:00, 13:00, 13:45 and 14:30. The last bar
  before a break or a close can be shorter.
- On `24x7` in New York, 240-minute bars open every four hours from midnight. On
  the day when the clock goes forward they open at 00:00, 05:00, 09:00, 13:00,
  17:00 and 21:00, and the last one has three hours.
- Bars of several days are counted from 1 January of each year, by the dates that trade, as in
  a backtest. The chart is made of [finer bars](#finer-bars); a market's own `2D` bars are
  refused behind a weekend. With `pineforge-live` 2.0.0 and 2.0.2 don't run a chart of `2D`, `3D` or
  `5D` live: there this program counted the dates without trading, too.
- Bars of several weeks are counted in each year from its first Monday, bars of
  several months from its January. The days before that Monday belong to the last
  bar of the year before. The last bar of a year can be shorter. With
  `--native-config` weeks are counted on from Monday, 29 December 1969, and
  months from January of the year 0.
- A bar of a week or a month carries the opening of its first day that trades. On a
  stock exchange a week that begins with a holiday opens on Tuesday, and January on the
  2nd or later. With `--native-config` the bar carries the opening by the usual hours.

The warmup is checked in the same way before a ledger is created. In bars mode a
missing bar is refused, and the refusal names its time. So a day off of the
exchange belongs in the run's `session_holidays`, a short day in its
`session_corrections`. The list is described below.

The configured warmup never produces webhook actions, but it can establish a modeled
position and pending orders. No action tells of an entry made there, but one
will tell of its exit. So before the first new input the runner says once on
stderr what the strategy holds after the warmup and the recorded inputs: each
open lot with its side, units, entry price and entry ID, the oldest first, or
`nothing`:

```text
pineforge-live: notice: before the first new input the strategy holds long 2 at 101.5 "Long"; long 1 at 103 "Add"
```

Orders that still wait are not in this line, and a module without the current
engine layout stamp gets none. Your broker bridge must reconcile actual
account state before enabling submission; the runner does not read it.

What the engine has to warn about comes on stderr, too, each warning once: those of the
warmup and the recorded inputs ahead of that line, a later one behind the input that brought
it, or up to a minute later if the script calculates on every history tick over a long history.
A new start says those of the run so far again. A line has the warning's name, mostly what
to do, and the facts. A backtest has the same ones in its report, and
[its page](../docs/pages/report-schema.md) explains them:

```text
pineforge-live: warning: symbol_facts_by_default: give them in the --syminfo file, or before the run with the strategy_set_syminfo functions (currency: USD, mintick: 0.01, pointvalue: 1)
```

Save the CSV example above as `history-15m.csv` and the three lines of [Tick mode](#tick-mode)
as `events.jsonl`, and this command runs as it stands. The secret signs the messages to the
receiver. The run reads it from the environment and doesn't start without it:

```sh
export PINEFORGE_WEBHOOK_SECRET=a-secret-of-your-own
build-live/bin/pineforge-live run \
  --strategy build-live/lib/native-live-example.so \
  --warmup history-15m.csv --script-tf 15 --mode ticks \
  --feed events.jsonl --ledger orders.sqlite3 \
  --symbol BINANCE:ETHUSDT.P --name my-strategy \
  --syminfo type=crypto --syminfo currency=USDT \
  --syminfo mintick=0.01 --syminfo pointvalue=1 --syminfo qty_step=0.001 \
  --webhook-url https://receiver.example/order-actions \
  --webhook-secret-env PINEFORGE_WEBHOOK_SECRET
```

`receiver.example` is no real address, so this run ends with a message that wasn't delivered.
Its order stands in the ledger all the same:
`build-live/bin/pineforge-live actions --ledger orders.sqlite3 --after 0` prints it. For a run
with play money only, leave out the two webhook options: it sends nothing.

Native strategies use `--native-config FILE` instead of `--input` /
`--override` / `--syminfo`. The file is a strict JSON object with `run`,
`clock`, `instrument` and `execution` keys. Explicit CLI clock/symbol flags
must equal the file; omitted CLI clock values take the file. `input_tf` is the
timeframe of the warmup and of the `bar` events, and `script_tf` may be a longer
one, for example `"5"` and `"15"`. The calendar checks above hold for these bars
as for a Pine chart. An optional `"closing_prints": "last"` in `execution` says that
the feed sends a closing print at the last close of each trading day, and `"all"` that it
sends one in front of each break inside that day as well. The module's chart bar then
waits there for the print. The native examples are
`native-market-example` and `native-selected-example`; the latter demonstrates
host-sized terms, exact reversal, and a selected current-point close.

### Finer bars

With `--mode bars` the warmup and the feed of a Pine strategy can hold closed bars
of a finer timeframe that divides the chart's:

```sh
build-live/bin/pineforge-live run \
  --strategy build-live/lib/native-live-example.so \
  --warmup history-1m.csv --input-tf 1 --script-tf 15 --mode bars \
  --feed minutes.jsonl --ledger finer-bars.sqlite3 --symbol BINANCE:ETHUSDT.P
```

The runner cuts the chart bars out of them. The strategy gets whole chart bars only,
so its trades, its requests and its report are those of a run on chart bars. A chart
of several days, such as `3D`, is made in another way: see below the list.
**A request that isn't a multiple of the chart's timeframe,** such as an hour on a chart of
45 minutes, 45 minutes on one of 30 or 90 on one of 60, with a feed of finer bars:
`pineforge-live` makes it from the chart's bars, a backtest over the finer bars from those,
so the trades differ. The run says so on the screen (`request_timeframe_not_multiple`). Test
over bars of the chart's own timeframe, then every trade is the same; or request a multiple.

- Both files hold bars of `--input-tf`, each labelled at its own session-aware
  opening. A missing one is a gap, as on a chart of that timeframe.
- A chart bar goes to the strategy with the last finer bar that is due in it, by the
  hours of the market and the run's list of days off and short days. Where these leave
  open whether another one comes, it goes with the first bar after it: before an evening
  beside a day off, on a listed day off that trades all the same, and on a weekend day,
  which a feed can hold when the hours name no days. A `time` event hands it over at once
  if no finer bar can come in it after that time.
- On a daily chart trading on a listed day off belongs to the next day that trades, as in
  a backtest. The strategy gets both as one bar, with the last finer bar of that next day.
  A weekend day of which the feed has bars can be that next day, too.
- A week or a month that ends with listed days off goes to the strategy with the last
  finer bar of its last day that trades. Trading on these days off opens the next week or
  month, as in a backtest. Bars of a weekend day behind such a day off go on in that next
  one. A backtest that joins its chart from finer bars counts both into the week or month
  before.
- With `--syminfo closing_prints=last` the last chart bar of a day waits for the closing
  print, one more finer bar stamped at the close itself, and holds it. A later bar or a
  `time` behind the close hands it over without one. A print that comes behind such a
  `time` is refused, and the run stops: send no `time` behind the close before the print
  has come. If the setting is missing, such a
  finer bar is refused at the usual close. With `closing_prints=all` a chart bar that a
  break inside the day cuts short waits for its print in the same way. With `last` it waits
  for nothing and goes to the strategy with its last finer bar. A print in front of the
  break that would lie in it is taken then and is in no chart bar. A notice on standard
  error names the first one.
- On a short day in `session_corrections` finer bars can still come while the usual hours
  run. The chart bar that the early close cut short has gone to the strategy by then. A
  finer bar that would lie in it is taken and is in no chart bar. A notice on standard
  error names the first one. The later ones make chart bars of their own.
- When the hours name no days, a weekly chart waits after Friday for any weekend
  bars inside those hours. They count toward that week. The first bar of the next
  week or a `time` event that rules out further bars closes it. A missing weekday
  bar is still a gap. To close the week on Friday, name the weekdays explicitly,
  for example `0915-1530:23456`.
- The warmup can begin and end inside a chart bar. The first one is then made of the
  rows that are there, and the rows of the last one wait for the feed. So does a chart
  bar that ends the warmup on a listed short day. The file has to hold the end of at
  least one chart bar.
- A chart bar that is unfinished when the feed ends doesn't reach the strategy.
- Each finer bar is an input of its own in the ledger and for `--max-events`.

A chart of several days, such as `2D`, `3D` or `5D`, counts the dates that trade. There
the strategy gets the finer bars themselves and joins them, so its chart bars, trades and
requests are those of a backtest over the same finer bars. On a market that closes on some
dates, as at a weekend, only finer bars make such a chart, `--mode bars --input-tf 1D` for
example. With single trades (`--mode ticks`) or ready-made bars of `2D` the run stops at its
start there and names a gap in the history. What differs from the list:

- A chart bar ends with the last finer bar of its last date, a Friday's too when the
  hours name no days. A weekend day of which the feed has bars counts as a date.
- A chart bar that opened before the first bar of the warmup is left out. The script
  begins with the next one.
- The report values an open position at every finer bar, not only where a chart bar ends.
- A day off that you add to the run's list only after it has stopped the run can come too
  late: when a chart bar has ended right in front of it. So can a short day with which a
  chart bar ends. The next start is refused then with `native replay state/action count
  mismatch`, and the run needs [a new ledger](#begin-a-run-anew). Inside a chart bar the run goes on. So name
  the days of the whole year when you begin.
- A weekday without bars stops the run, as on every chart. If a `time` event goes past it
  instead, the run goes on and counts the day as a date. A backtest leaves it out if it was
  told no day off at all. So name such a day, too.

### Upgrading from 1-minute input

No ledger of 1.16.0 or an earlier version goes on with 2.0.0: every strategy library
has to be built again, and a ledger belongs to one build of its library. Begin
[a new ledger](#begin-a-run-anew). The old one's unsent actions stay
behind. Don't have the previous runner deliver them beside the new run: it doesn't know of them,
and your account would hold something else than the strategy.
On a market with trading hours first take the minutes in which it is closed out of the
warmup file and the feed: they are refused, and the refusal names the first one.

Ledgers that a runner before 1.4.0 made of one-minute input under a coarser script
timeframe are refused instead of silently migrated, also by a run on
[finer bars](#finer-bars). In both cases stop the old deployment, inspect its delivery
status, and resolve or deliberately redeliver failed/unsent actions using
the old ledger and deployment identity. For phase-A ledgers that have never
been resumed by a routing-aware runner, drain and reconcile using the previous
runner binary before moving to chart input. The new runner's `status` and
`actions` commands can inspect these ledgers, but its `run` refuses them; a
new-runner `run`/`redeliver` cycle cannot prepare them for redelivery. Keep the
old ledger for audit.
Reconcile open positions with the receiver or broker before enabling a
replacement deployment: the runner does not close, migrate or reconcile
external positions. A fresh ledger transfers neither old unsent actions nor
open positions. Redeploy with [a new ledger](#begin-a-run-anew), on chart-spaced warmup and feeds or,
with `--mode bars`, on the one-minute bars themselves. Restoring the old
configuration does not make the old ledger runnable with the new binary. Do not change
the session/timezone to bypass calendar admission.

An accidental settings or routing identity mismatch in an otherwise compatible
deployment can be resolved by restoring its original configuration. With an address for its orders
decide first whether it is to go on, by step 6 of
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810):
what it missed meanwhile leaves at once, at the price of that moment. The
input-1/coarser-clock upgrade specifically requires the reconciliation and new
ledger above.

Keep symbol metadata consistent with the corresponding backtest. `--syminfo FILE` reads the
JSON file that a backtest takes, with the hours, the time zone and the `tickerid` in it.
What follows is a file if it has no `=` or a `/` ahead of its first one, such as
`./symbol.json`; one file at most. `--market-profile NAME` chooses the facts of a market that
come with PineForge, and `pineforge-live --list-market-profiles` prints their names. What you
say yourself counts first, name by name, and the profile last:
[The facts of a market](../docs/pages/configuration.md#market_facts).

A single field counts before both. `--syminfo NAME=VALUE`
takes every field that a backtest's `PINEFORGE_SYMINFO` file takes, for example `type`,
`currency`, `session_kind`, `regular_hours`, `mintick`, `qty_step`, `pricescale`, `margin_long`,
`currency_rates` or `series_origin_ms`. The market's id, hours and time zone have options of
their own: `--symbol`, `--session` and `--timezone`. Give the days one by one,
`--syminfo session_holidays=20260101` and `--syminfo session_corrections=20261127=0930-1300`.
Days off on the line take the place of the list in your file. Hours of single dates join those
in the file: what the line says of a date counts, and the file's other dates stay.
For `type` use [the words of a backtest's file](../docker/README.md#instrument-metadata-pineforge_syminfo).
`closing_prints` describes the feed and not the symbol. It is `false` or `0` for a feed without
such prints, `last` for one that sends a print at the last close of each trading day alone, `all`
or `2` for one that sends it in front of each break inside that day as well: on the line, in
the file and in a native config alike. `true` and `1` are `last` where the hours have no break.
A name that the runner doesn't know, such as `sector`, goes to the strategy as you write it,
and a notice on stderr says so.
`qty_step` and `mincontract` must be finite positive numbers. The runner forwards
both through the existing numeric metadata setter: `mincontract` supplies the
quantity grid when `qty_step` is absent; an explicit `qty_step` wins in either
CLI order. For example, `--syminfo mincontract=0.00001` supplies a grid without
also declaring `qty_step`. Omitted values retain the engine defaults; a symbol
name alone does not download instrument metadata. `--session` defaults to `24x7`,
`--timezone` to `UTC`;
`--chart-timezone` is independent and defaults to the engine UTC chart path.

**A US share with early and late bars,** 04:00 to 20:00, needs these facts, and its days off:

```bash
--session 0400-2000 --timezone America/New_York --syminfo regular_hours=0930-1600 \
  --syminfo extended_hours=0400-2000 --syminfo session_kind=extended
```

For a share in New York `--market-profile us-shares-extended` says all of that but the days
off. On a chart whose bars begin and end with the regular hours, such as one of 30 minutes,
the live run then makes the trades of its backtest, also by requests of `60` and `D` and by
`session.islastbar`, if that backtest has the same facts; on others a requested day differs,
as said above. With `--session 0930-1600` alone
the run refuses such bars at its start. Single trades outside those hours go through if the
history file has no such bars, with a warning. The day then ends at 16:00 for the script,
though trades go on, so leave them out or give all the facts above.

A market that is closed on some days, or open for a part of them, needs a list of
these days. Repeat `--syminfo session_holidays=20261225` for each day off, and
`--syminfo session_corrections=20261224=0930-1300` for each day with hours of its own.
A native configuration has both lists in `instrument`, as
`"session_holidays":[20261225]` and `"session_corrections":[[20261224,"0930-1300"]]`.
A date in `session_holidays` names the trading day whose last part ends on it. On hours that
begin with the day session and have the night behind it, such as `0845-1345,1500-0500`, that
is the next date, and Monday's for a Friday. A market that was shut on Thursday, 10 October
2024, needs `20241011` there, and `20241010` with the night first, as in `1500-0500,0845-1345`.
The checks of the warmup and of the feed go by the list. A day that it leaves out
stops the run at the next bar, because it can't be told from lost bars, and the
refusal names the first missing bar. The check of the feed goes by the list of all trading
days as well, if `--syminfo symbol_calendar_days` and its times give the strategy one: no
bar is due where it has no day. The check of the warmup doesn't: name the days off that lie
in the warmup in `session_holidays` in any case. The list of days off and short days can
grow while a deployment runs: add
the day and start the runner again with the same ledger (with real orders as
step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) says). A list that names another
day before the last recorded bar's is refused, and so is one that ends a requested
period at an earlier bar than the run did. So a script with a request needs a short
day in the list before that day's last bar comes, and a day off before the last bar
ahead of it. A chart of days, weeks or months made from [finer bars](#finer-bars) needs
a day off that trades in the list before that day's own last bar comes. One of several
days, such as `3D`, needs both kinds of days as a script with a request does, if one of its
bars ends there. If a day comes too late, begin [a new ledger](#begin-a-run-anew). A script
that orders by the end of a week or a month, such as `time_close("W")`, needs a day off in
the list before that week or month begins.

A market profile can change, and your ledger goes on all the same, with the library that began it.
The run keeps the facts that it began with. From the profile of today it takes the days off and
the short days from the day of its last recorded bar on, and the start names those that are new.
If the profile has other hours now, another price step or another day in the past, each start
names that, too. A new ledger takes the profile as it is today.

What you change yourself stops the start: a value on the line or in your file, another profile,
or none any more. The refusal names each fact with both values, as in `mintick 0.01 -> 0.25`.
Put it back, or begin [a new ledger](#begin-a-run-anew).

The ledger keeps all these facts, the profile's and those of your own file:

```sh
sqlite3 orders.sqlite3 'SELECT market_profile FROM metadata' > facts.json
```

With `--syminfo facts.json` in the place of `--market-profile` and of your file the run goes on
by them alone, without the profile's later days. Do that also when a new day in the profile has
come too late for this ledger. (Beside a file of your own that is longer than 1 MiB the ledger
keeps the profile's facts alone, and a refusal names none.)

Some markets state hours that close a little behind the end of their last bar, such as
`0845-1346` with bars of 15 minutes that end at 13:45. The minute that is left counts as
the beginning of another bar, that bar never comes, and the run stops at the end of the
first day. Write the later close as an extended one: `--session 0845-1345E0845-1346`.

Repeat `--input TITLE=VALUE` and `--override KEY=VALUE` for strategy settings.
Those setters belong to the compiled strategy; it must validate unsupported
settings, and what it refuses stops the run before the ledger exists.
`--override backtest_fill_limits_assumption=N` works with every library: a limit
order fills only after the price has passed it by N ticks. A library that wasn't
built with this version's engine and doesn't report its own number is refused until
you give one. The bundled example has no inputs or configurable overrides. It also exports
`run_backtest`/`run_backtest_full`/`report_free`, so the same C++ strategy can
be loaded by either a batch or native live harness.

`--syminfo currency_rates=JSON` gives the rates between two currencies: for an
account in another currency than the symbol's, and for the script's own conversions.
The list has [the form of a backtest's](../docs/pages/configuration.md#rates-between-any-two-currencies),
and its rates count at the same times. A run knows the rates that it was started with,
and the last one goes on. They are part of the deployment identity, so other rates
need [a new ledger](#begin-a-run-anew). The account's own rate is taken on closed bars only: with
`--mode ticks` such an account is refused. On Linux one argument holds at most
128 KiB, about 5,000 rates.

A strategy's own arrays, matrices and maps end where these options say:

| Option | Without it, in a converted script | Without it, in a native strategy |
| --- | --- | --- |
| `--limit-array-elements N` | 100,000 elements | the runner doesn't bound its containers |
| `--limit-matrix-elements N` | 100,000 cells | no end |
| `--limit-map-pairs N` | 50,000 pairs | no end |

`N` is a whole number from 0, and 0 means no end. The strategy takes the numbers
when it is made and keeps them. A checked strategy names an end other than its
default in its settings receipt, so it is part of the deployment identity: a
ledger is resumed with the ends it was started with. A list that goes past its
end stops the strategy with the errors of the [failure codes](../docs/pages/run-failure-codes.md).

## Feed format

The feed is a small, broker-neutral JSON contract. Your external feed adapter
normalizes a provider's bars or ticks into PineForge events; the runner accepts
**only** these events. Raw exchange messages, venue fills, incomplete
`forming` bars and provider heartbeats are refused with an error pointing
here. Translation, subscriptions to exchanges and gap healing belong outside
the engine and runner, in that adapter.

`--feed -` (the default) reads stdin; `--feed events.jsonl` reads a file,
one JSON event per nonempty line. `--feed-url https://your-feed.example/events`
polls a **complete JSONL
snapshot** (maximum 4 MiB) every `--poll-ms` (default 1000); `--check` fetches once, **and sends the orders of
that one list as every run does: to try a line without orders, leave the address for your orders
out, and name a ledger that no run of yours has. That ledger doesn't take the address later: begin
the run itself by [Begin a run anew](#begin-a-run-anew)**. A polled address is intended for bounded
snapshots, not an indefinitely growing archive. **A list that has grown past 4 MiB, about 50,000
trades, ends the run (`response_too_large`), at every start again, with your position open. Don't
throw its oldest lines away, that ends it, too (`input conflicts with committed prefix`). Look into
your account, and decide by step 6 of [the list on live
runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810). To go on, start the same
ledger with `--feed -` and `--from-input N` in place of `--feed-url`, and hand in what comes behind
the first N lines, and then each new one as it comes: where the input ends, the run ends, too (N is
`input_cursor` in `pineforge-live report`; a line with a `batch` counts as one, an empty one not at
all). One question that gets no answer, or an error, ends the run as well: the same line, started
again, goes on. If it has stood for a while, decide by step 6 first: what fell due meanwhile leaves
at once.** Redirects and URL user information are refused; TLS is verified.
Plain HTTP/WS requires an explicit `--allow-insecure-http` for local testing.

`--feed-url wss://your-feed.example/events` receives complete UTF-8 WebSocket
messages up to 1 MiB.
An optional `--subscribe subscription.json` sends that file as the initial
text subscription/authentication message. Feed requests never receive webhook
HMAC or idempotency headers. WebSocket close, malformed/binary frames or an
idle/message timeout stop the runner. Reconnection and gap healing are not
guessed: reconnect using your feed service's resume mechanism and a verified
input prefix/tail. With an address for your orders decide first whether the run is to go on, by
step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810):
what it missed meanwhile leaves at once, at the price of that moment.
Neither feed deadline is set unless you give it; see
[service operation](#service-operation) for independent idle/assembly controls.

HTTP and WebSocket URLs identify **your own normalized feed service**, never
an exchange. All sources use the same event shapes below. A JSON array of
1..1024 events, or `{"type":"batch","events":[...]}`, is an atomic input
message; nesting and empty batches are refused. For HTTP, each snapshot line
contains one event or one such batch. No source receives webhook credentials.

### Tick mode

```json
{"type":"tick","ts":1800001,"seq":1,"price":102.5,"qty":0.2}
{"type":"tick","ts":1800010,"seq":2,"price":103,"qty":0.1}
{"type":"time","ts":2700000}
```

These ticks follow the illustrated `history-15m.csv`: its two confirmed
bars end at `1800000`, and completeness at `2700000` seals the next 15-minute slot.
Use `--mode ticks`. Trade sequence numbers must be positive and contiguous
(`last + 1`); a sequence hole stops processing rather than fabricating trades.
Exact duplicates may be replayed as the recorded input prefix on reconnect;
changed records or duplicates introduced at new input indexes are refused.
Timestamps cannot
regress. **A trade that is older than the last one that the run has had, even by a millisecond, or
older than your last `time`, ends the run (`native tick timestamp is backwards`), at every start
again, with your position open. Leave it out and don't count it in `seq`, as `my_stream.py` of
lesson 7 does, else the next one ends the run as well (`tick sequence gap or regression`). If `seq`
is the exchange's own number, take as many off each later one as you have left out since the run
began, behind a stop as well.** Every tick updates native OHLCV and runs resting-order evaluation
at its observed price/time. Strategies calculate on script-bar close, and one
that declares `calc_on_every_tick=true` on each trade as well. An explicit
`time` event declares input completeness before that
timestamp; it must not precede delayed trades. A bare wall-clock heartbeat
does not prove that completeness. Crossing a boundary also closes prior
input bars. A chart bar that the close cuts short, such as the last hour of
`0930-1600`, ends with the first `time` at the close or behind it. Where
`closing_prints` promises a print, a `time` at the close itself is not enough: trades
stamped there still belong to the bar. A native host gets a zero-volume bar at the last price for each
quiet in-session interval, unless its run sets `quiet_interval_bars` to `false`;
a Pine strategy gets none. Configured out-of-session intervals make no bar.
The file for `--native-config` has no key for `quiet_interval_bars`. A program that
needs it gives all its settings itself, in `prepare_native_begin`, and runs without
that option.

### Feed field validation

Fields are strict: unknown keys are fatal and JSON numeric strings are not
numbers. All fields shown below are required, except `qty`, `v` and `trade_count`.

| Field | JSON type | Range |
| --- | --- | --- |
| `type` | string | `tick`, `time`, `bar`, or `batch` |
| `ts`, `bar.ts_open` | integer | Non-negative milliseconds, within int64 |
| `seq` | integer | Positive uint64; subsequent ticks are contiguous |
| `price` | number | Finite |
| `qty` | number or null, optional | Finite and non-negative; null or absent leaves the trade's bar without volume |
| `bar.o`, `bar.h`, `bar.l`, `bar.c` | number | Finite, valid OHLC range |
| `bar.v` | number or null, optional | Finite and non-negative; null or absent for a bar without volume |
| `bar.trade_count` | integer, optional | Non-negative uint64; accepted but ignored |
| `events` | array | 1..1024 non-batch events |

Unlike the retired provider parser, `forming` is refused, tick mode uses
explicit `time` boundaries, and duplicate input is accepted only as an
index-aligned identical prefix, including identical message framing.

### Confirmed OHLCV mode

```json
{"type":"bar","bar":{"ts_open":1800000,"o":102,"h":104,"l":101,"c":103,"v":4}}
```

Use `--mode bars`. Each Pine event is a confirmed bar of the chart's timeframe or
a [finer](#finer-bars) one. The engine executes its established OHLC path on each
chart bar's close.
Missing active-session bars, invalid prices, regression
or mixed tick/bar input are refused. A later bar cannot silently supply a
missing active interval. This mode does not invent synthetic trade ticks.

If nothing traded for a while, for example in a daily pause that the session
doesn't name, say so before the next bar:

```json
{"type":"time","ts":4500000}
{"type":"bar","bar":{"ts_open":4500000,"o":103,"h":105,"l":102,"c":104,"v":2}}
```

A `time` event says that nothing traded up to that time, so no bar is missing
before it. It makes no bar and moves no order, but it can be the end of a chart bar that
is longer than the input ([finer bars](#finer-bars), or a native module with a longer
`script_tf`), which is then calculated. A bar that opens before
that time is refused after it, and so is an earlier `time`. A native host that runs
on bars sets `quiet_interval_bars` to `false`: otherwise a `time` before the
first bar makes bars of the quiet intervals, and the run then takes ticks only.
The host sets it in `prepare_native_begin`; the file for `--native-config` has no
key for it.

Tick and bar modes share strategy/indicator/order implementations but can
produce different fills: ticks reveal an actual intrabar path, whereas OHLC
bars require the backtest's path assumptions. Native fills are simulated
engine actions, not broker execution acknowledgments. A strategy calculates on
each bar's close. One that declares `calc_on_every_tick=true` also calculates on
each trade and needs `--mode ticks`. Regenerated libraries expose the
versioned [compiled execution-capabilities receipt](../docs/strategy-capabilities.md).
The capability extension and receipt-based runner admission are available
**since 1.2.0**.
Before beginning execution or binding the ledger, the runner refuses compiled
`calc_on_every_tick=true` with `--mode bars`, which has no trades inside a bar, and
`calc_on_order_fills=true`, because a fill starts no calculation in a live run.
It takes `use_bar_magnifier=true` and `calc_on_every_history_tick=true`, which work
on history only: new bars never use them. The warmup is history and has history ticks,
so it makes the trades of a backtest over the same bars. It runs without the bar
magnifier, so there its trades can differ. A notice says so for each switch.
One chart is the exception: `calc_on_every_history_tick=true` is refused at the start on
a chart of several days, such as `3D`, that is joined from shorter bars, where the history
ticks would count other dates than the chart does
([Backtest vs live](../docs/pages/streaming.md#backtest_vs_live)).
It also takes `fill_orders_on_standard_ohlc=true`, which changes nothing here because
the runner's chart has the market's own bars, and any `backtest_fill_limits_assumption`.
It also refuses an account in another currency than the
symbol's (`--syminfo currency=CODE`, else USD) when the run has no rate between them,
auxiliary/native security feeds, recorded request series, historical probe/tail
overrides and unresolved execution requirements. With the optional confirmed-bar
receipt (since 1.3.0) a live run takes every `request.security` of the chart's own
symbol whose period isn't below the chart's, with any expression, any `gaps` and
any number of them, and `varip` on every chart period, in every market. Both need
closed bars, the chart's own or finer ones.
Another symbol, a period below the chart's or one that is only known while the
script runs, `barmerge.lookahead_on`, lower-timeframe arrays and unpinned requests
are refused by name before any ledger exists, each with
[its reason](../docs/strategy-capabilities.md#confirmed-bar-extension). In some hours
with an extended close before a break, a period whose bar can end before it has traded
is refused too.
With the same receipt a live run takes `process_orders_on_close=true` (POOC) on closed
bars, declared or set with `--override`, with every kind of order; on ticks it is refused.
Libraries with only the original receipt keep their previous request, POOC and
varip refusals. A library without any receipt still warns and runs; that
compatibility path does not prove eligibility. It runs with the
`backtest_fill_limits_assumption` it was compiled with. An older library that
declares no engine layout cannot report that number and is refused: rebuild it,
or name the number with `--override backtest_fill_limits_assumption=N`.
The error otherwise names the declaration or requirement.
An override cannot erase an unsupported compiled declaration.

**Orders on the close and a broker.** With `process_orders_on_close=true` an order
fills at the close of the bar it was given on. The runner reports it once it has that
closed bar, and then that price can no longer be had from a broker: whatever the
broker trades at comes later. An order given on the last warmup bar fills inside the
warmup, so no action reports it.

**History and new bars.** The warmup is history and every new bar is realtime, also when a
restart works those out again. A live run takes `barstate.ishistory`,
`barstate.isrealtime`, `barstate.islast` and `barstate.islastconfirmedhistory` where
only the chart reads them. Every new bar is the chart's last one, so a script that
closes its position on the last bar closes it on every new bar, as on a live
TradingView chart, while a backtest has one last bar.

The receipt does not prove arbitrary batch-versus-stream equivalence. For requests
`tests/live_request_equivalence.py` compares whole reports of compiled strategies,
one run over all bars against live runs, and a set of them has a runner tape E2E
comparing actions and every cumulative report field, including recovery. Uses of
`timenow` are conservatively refused by name: generated code reads the current bar
timestamp in both warmup and realtime, not Pine's wall clock. `last_bar_index` and
`last_bar_time` are also refused by name, because a stream's delivered endpoint
differs from the completed batch's final bar. These uses are refused **including
display-only use (plots, labels, tables)**: the receipt conservatively records
their use and does not certify that display-only code cannot influence strategy
execution. The four `barstate` flags above are refused inside a request, because a
requested bar has none of its own. Installed historical-only feed/FX data remains subject
to the existing stream-begin validation. A present but malformed, incomplete or
unknown-version receipt is refused. A library lacking the extension
**warns and runs with today's legacy behavior**, if its
`backtest_fill_limits_assumption` is known (above); the warning says eligibility
cannot be proved. Recompile it to obtain the check. Accepted receipt bytes are
hashed into the deployment identity after the settings receipt, before routing
wrapping, and emitted as
`execution_capabilities` in the final JSON summary (`null` for old libraries).

Confirmed-bar stream fixes also close the earlier default-sized both-sided stop
discrepancy (the historical audit measured batch 276 versus stream 277 trades).
POOC and all requests remain refused by the original-only receipt policy; the runtime's
new equivalence tests do not automatically widen runner admission. See
[Backtest vs live](../docs/pages/streaming.md#backtest_vs_live) for deliberate
historical look-ahead differences and for days that the run's list leaves
out. Capability checks do not change default batch computation, matching
or margin.

## Durable orders and recovery

One process holds an exclusive lock beside the SQLite ledger. Each successful
feed message commits its normalized event or batch, observable engine/stream hash and
ordered immutable webhook events in one database transaction. Network delivery
starts only after commit. A failed engine/database operation ends that
process; it never continues with an advanced but uncommitted strategy.

Restart uses the original strategy/warmup/settings. It loads the
[saved state](#the-saved-state), or replays the warmup, then replays the
committed inputs after it, and compares hashes and every
action payload before sending anything. Report export can start at a verified
checkpoint, which holds no strategy state. Hand-written strategies must be
deterministic and avoid external
I/O/random state influencing decisions. The hash covers observable engine and
stream state, not arbitrary C++ private variables.

Replay fails closed if changed timezone rules or session configuration make
recorded input incompatible with the calendar. A cadence or input-gap refusal
can indicate this change, even when the feed bytes are unchanged. Restore the
original compatible environment and configuration, or reconcile the old
deployment and redeploy with [a new ledger](#begin-a-run-anew); do not relabel recorded bars to
bypass the refusal. If you restore them, decide by step 6 of
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
whether the run is to go on: with an address, what it missed meanwhile leaves at once.

Files and HTTP snapshots normally repeat the full normalized event prefix;
matching records are skipped, changed records are refused. `--from-input N`
declares the zero-based first **nonempty feed message** in a resumed
file/stdin/WS tail; it cannot skip beyond the recorded count. An atomic batch
of multiple events uses one index. HTTP snapshots always begin at index zero. The final
stdout JSON reports `inputs_committed`; use that cursor with a feed adapter that
can resume exactly. `--max-events N` counts newly committed nonempty feed
messages, not individual batch elements or order actions. It stops only
between atomic messages. `last_tick_sequence` reports the last committed
source tick sequence for adapter-specific resumption. JSONL
also accepts `{"type":"batch","events":[...]}` with 1..1024
normalized tick/bar/time events.

`--feed-complete` says that a feed which ends by itself (a file, stdin or the one snapshot of
`--check`) is over for good, such as a recording or an expired contract. The runner then
commits one more input, `{"type":"stream_end"}`, with the actions and the report of the last
chart bar, if that bar's trading is over; a bar that still forms isn't calculated.
`inputs_committed` counts this input, too. The ledger is final after it: a further input is
refused, and you begin [a new ledger](#begin-a-run-anew). A stop by a signal, by `--max-events` or by the
ledger's limit leaves the ledger open, and so does every run without the option.

The webhook payload schema is `pineforge-native-order-action/v1`:

```json
{"schema_version":"pineforge-native-order-action/v1","event":"order_action","event_id":"...","deployment":"...","strategy":"my-strategy","symbol":"BINANCE:ETHUSDT.P","timeframe":"15","sequence":1,"timestamp":1800001,"bar_index":2,"order":{"id":"Long","comment":"","action":"buy","leg":"entry","contracts":1,"price":102.5,"reduce_only":false,"entry_incarnation":7}}
```

`event_id` is stable over retries and recovery. The request includes
`Idempotency-Key`, `X-PineForge-Event-Id` and, when configured,
`X-PineForge-Signature: sha256=<HMAC-SHA256 of exact body bytes>`. Quantity and
price come from actual engine fill observations, including same-input
roundtrips and partial exits; no net-position-only inference is used.
Units below zero go out as that many contracts the other way.
The exit of such a lot has `reduce_only` false, since it can make the position larger.
Pending-order create/replace/cancel operations are not fill actions.

`order.id` is the id the script gave to `strategy.entry`, `strategy.exit` or
`strategy.order`. A close has the name of its own order:

| Close | `order.id` |
|---|---|
| `strategy.close("L")`, whole or partial, and `strategy.close("")` | `Close entry(s) order strategy.close_<k>`, where `<k>` is the place of that call in the script, counted from 0 |
| `strategy.close_all()` | `Close position order` |
| Margin call | `Margin call <n>`, numbered from 0 |
| Limit `strategy.risk.max_drawdown` | `Close Position (Max Drawdown)` |
| Limit `strategy.risk.max_intraday_loss` | `Close Position (Max intraday Loss)` |
| Limit `strategy.risk.max_intraday_filled_orders` | `Close Position (Max number of filled orders in one day)` |
| Limit `strategy.risk.max_cons_loss_days` | `Close Position (Max consecutive loss days)` |

1.16.0 sent other names. The [change log](../CHANGELOG.md) lists both, under
"breaking for webhook alerts".

With `--order-events` the ledger also holds what happens to an order beside its fills, for
example to see why it never traded: `order_create`, `order_replace`, `order_cancel` and
`order_reject`, the last two with a `reason`; `order_quantity_bound` and `order_arm`, when
the fill of an entry gives an exit its size and the exit begins to work; and
`order_no_effect`, when a close finds nothing to close. These records have the schema
`pineforge-native-order-event/v1` and the terms of the order. `actions` prints them in their
order with the fills, and no webhook gets them. The option belongs to the deployment's
identity and changes every `event_id`: give it at the first start of a ledger and at every
later one.

Delivery runs independently of computation, in commit order with bounded
per-target concurrency. A receiver can accept a request before its result is
durable, so it must deduplicate the idempotency key. HTTP errors are final;
only transport errors receive bounded retries. Failures stay visible in the
append-only delivery log and `status`; use `redeliver --failed-only --from N` to resend those
from number N on, if your receiver is one of those [for whom it is](#live-redelivery-control-files):
without `--from` every failed one since the run began leaves. No HTTP
failure stops or influences the strategy. With no webhook, actions are still
committed and can be read with `actions --follow` ([from which line on](#3-webhooks-are-optional)
matters, if a program deals them). See routing below for v2,
per-target HMAC, delivery configuration and migration details.

This runner has its own ledger/schema and native tick semantics. It does not
open journals of the retired Python `pineforge-live` runtime, and that runtime's
evidence does not validate this execution path: record native parity and
recovery evidence before replacing a Python deployment.

See [Backtest vs live](../docs/pages/streaming.md#backtest_vs_live) for the
confirmed-bar contract, historical look-ahead exceptions, missing-bar refusal,
and the current `calc_on_order_fills` limit.

### Begin a run anew

**If you begin a run anew, stop the old one first, and see to it that nothing starts it again.**
Beside the new one it goes on sending: each order is dealt twice then, and no screen says a word of
it. If a service or Docker starts it, the lines in front of the six steps of
[the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
say how to stop it, and what you must see then.

**With an address for your orders (`--webhook-url` or `--webhook-routes`) another name behind
`--ledger` alone sends every order since the end of the history file once more,** and the program
of 2.0.2 doesn't say so. The new run also holds what its history gives it, and not what your
account holds, and what the old ledger hasn't sent stays behind.

So wherever this guide says "a new ledger", do two things:

1. Look whether you need one. If the start is refused because you have changed something (the
   history file, the strategy, a setting, the address, the routes), put it back to the letter:
   the old ledger goes on then, as after any stop. Read step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
   first: it says what leaves at that moment, and when to begin anew instead.
2. If you need one, stop the old run, then begin by steps 3 and 5 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810):
   first without the address and with a history that reaches up to now, then compare what the
   strategy holds with your account, and only then with the address.

**A program of your own that reads the orders with `pineforge-live actions` and deals them is such
an address, too:** let it read only the ledger that step 5
begins, not before that step, and the first time from its first line on (`--after 0`). The number
that it has kept belongs to the old ledger: with it the first orders of the new run never reach the
program, and nothing says so. After that it goes on with
[a number of the new one](#3-webhooks-are-optional). Only if nothing
deals the run's orders is another name behind `--ledger` enough.

### The saved state

A run keeps its state in `<ledger>.state`, beside the ledger. The next start
loads it and plays only the inputs after it, not the warmup and every input
since the beginning:

```text
pineforge-live: notice: loaded the state saved behind input 5000 and played 3 recorded inputs after it
```

The state is saved before the first new input and at every clean stop. In between the
run saves it when a start would need ten times as long for the inputs since the last
save as that save took. For each input it counts what the script took, and half a
millisecond to read and compare it. A save comes only behind an input that completed a
bar of the script, and all saves together take at most a hundredth of the time. So a
long run doesn't write its whole state at every bar, and after a crash the next start
has little to play again.

Measured with a small script and a year of one-minute bars behind it: a save takes about
0.2 s, in which the run takes no input. The saves write 12 MB a day with a bar a minute,
and 5.8 GB a day with ten trades a second. With a bar a minute a start after a crash took
3 seconds longer than one after a clean stop.

The old file stays until the new one is whole. A state holds all closed trades and the
whole equity curve: it grows with the run, and the ledger's folder needs room for two
of them.

The ledger stays the record of the run. A state is used only when it belongs to
the same library and settings, when the ledger holds the same state hash at its
input, and when the loaded run stands where the saved one stood and gives the
same report. The inputs after it are verified as in every replay. When anything
is wrong, the run says why and starts over with the whole replay:

```text
pineforge-live: notice: the saved state is not used, and every input is played again: the saved state is damaged in the block at byte 65582
```

So you can delete the file at any time, but for one case: with 2.0.2 a run with about three
thousand positions open at once doesn't start without it ([the list](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) has a row on that). `--max-ledger-bytes` does not count it.
Under `--process-memory-limit` the state goes to the disk and comes back in
pieces, so it can be larger than the memory of the run.

With another build of the script, or with other settings, the ledger refuses the
start, whether there is a state or not. Such a run needs [a new ledger](#begin-a-run-anew). You can add a
day off or a short day to the lists and keep the ledger. But the state was saved
without that day, so the next start plays every input again, once.

A new ledger also notes what it belongs to, part by part, each with a sum of its own.
Compare the notes of two ledgers to see which part is another one:

```sh
sqlite3 orders.sqlite3 'SELECT identity_parts FROM metadata'
```

| Name | The sum of |
|---|---|
| `library`, `warmup` | the file itself, as `sha256sum` prints it |
| `module` | what the library says of itself and of its settings |
| `facts` | the symbol, its hours, its time zone and its other facts |
| `listed_days` | the days off and the days with other hours before the warmup's last trading day |
| `settings` | mode, timeframes, name, `--input`, `--override` and the other options that the ledger is bound to |
| `webhook` | the receiver and the routes |
| `zone_rules` | what the system's files say of the time zones, with `--native-config` alone |

When a save fails, for example because the disk is full, the run says so, keeps the
last state and goes on. It tries again when the next save is due, a minute later at
the earliest, and at a clean stop.

A run that can't be saved says so before its first new input, with the reason,
and goes on. Its next start plays every input again:

```text
pineforge-live: notice: the state of this run is not saved, so its next start takes longer: only the run of a script is saved, and this is a program
```

- **A program in C++** is not saved yet. With 100,000 recorded one-minute bars its
  start takes about half a minute.
- **A strategy written by hand** on the Pine host has to name its members
  ([`strategy.hpp`](../include/pineforge/save/strategy.hpp)); otherwise the reason
  is `the script does not tell what it keeps`. If it forgets one, that member has
  its first value again after a load, and neither the state hash nor the report
  notices it before a trade differs. For a converted script the converter names them.
  Where it makes requests while it runs, inside another one for example, and
  doesn't say what they keep
  ([`runtime_context.hpp`](../include/pineforge/runtime_context.hpp)), the reason is
  `the script does not tell what the requests keep that it makes while it runs`.
  Once a strategy written by hand has sent a native order of its own, the reason is
  `a program with orders of its own is not saved yet`. The last state stays, and
  the next start goes on from there.
- **A script with a request inside another request** is saved, with one exception: the
  inner request reads an object that is made anew on every bar and holds a `var`
  array. The reason names the type of the array, for floats `the state points at a
  std::vector<double> that is not saved ahead of it`. Where the inner request reads
  the array itself, the run is saved.
- **An older library** that declares no engine layout is not saved:
  `its library does not say which engine it was built with`.

## Routing order actions to webhook targets

Implemented B1 routing is runner-only. The engine only computes; receivers are
your own applications, never exchanges or fill-ingestion endpoints.

### 1. Configuration
`pineforge-live run ... --webhook-routes routes.json` reads a strict JSON file. Unknown keys, an undefined target, or an unsupported selector fail at startup, before any input is read.
```json
{
  "schema_version": 1,
  "default_target": "default",
  "targets": {
    "default": {"url": "https://consumer.example/actions", "secret_env": "DEFAULT_HMAC"}
  },
  "rules": [],
  "delivery": {"max_in_flight": 1, "connect_timeout_ms": 2000, "total_timeout_ms": 5000,
               "transport_retries": 2, "retry_backoff_ms": [1000, 2000]}
}
```
- **This file sends all orders of a run to one address. With real orders keep to one address, and split them there.** If your program can't leave out a number that it has had, change `"transport_retries"` first, as [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) says at its top: with 2 an order whose answer takes longer than five seconds comes up to three times. A rule sends an order another way, or nowhere:
  - `"rules": [{"match": {"side": "short"}, "target": null}]` keeps the short side back, its entries and its exits.
  - `"rules": [{"match": {"side": "short"}, "target": "shorts"}]` sends the short side to a second address, with `"shorts": {"url": "https://short-consumer.example/actions", "secret_env": "SHORT_HMAC"}` as one more line under `"targets"`, with a comma behind the line before it. That is for two accounts: nothing keeps the order between two addresses.
  - With either rule no address gets every number (`sequence`). A program that waits for a missing one, as [`live/receiver.py`](https://github.com/pineforge-4pass/pineforge-release/blob/main/live/receiver.py) does, would wait for good, at the second address too, with exits behind it. Take no rule for such a program: send it all orders, and part them there.
- **Never send an entry another way than its exits, and never keep it back alone.** An exit has a name of its own: that of its `strategy.exit`, that of its close, such as `Close entry(s) order strategy.close_1` or `Margin call 0` ([the table](#durable-orders-and-recovery)), or, where a new entry turns the position, that of the new entry. So a rule with an entry's `order_id` doesn't hold for its exits: they go to the default target, and your account buys or sells what it never had, once each round. And in a turn it does hold for the exit of the position before: kept back with the new entry, that exit leaves the position open in your account. A rule by `side` holds an entry and its exits together, also in a turn.
- **Put right on 29 December 2026:** until then this example parted entries from their exits, with rules for "Long" and "Hedge". In our test the run held 1 after three rounds, and the account 4. If your file has such a rule, stop the run, compare your account with what the strategy holds, change the file and begin the run anew by the second point [there](#begin-a-run-anew): the old ledger refuses a changed file.
- Without `--webhook-routes`, `--webhook-url` / `--webhook-secret-env` retain one default target, exact v1 payload bytes and `Idempotency-Key = event_id`. Delivery behavior is not unchanged: HTTP errors are final, normal runs exit 0 despite delivery failures, `--max-attempts N` caps transport retries at `min(2, N-1)`, and timeouts default to 2 s connect / 5 s total. The webhook URL is optional; see §5 and the changelog for migration and recovery.
- With it, those two flags can only repeat the file's default target. A different value is refused, and so is a flag beside a `default_target` of `null`.
- URLs are HTTPS with no user info and no redirects. Plain HTTP stays a test-only opt-in.
- Secret values never appear in the file, the ledger, a payload or a log. They come from the environment variables that `secret_env` names, and a run doesn't start while one of them is missing or empty.
- Target URLs are stored in clear in the ledger's routing configuration for offline redelivery. A URL must not carry a token; use `secret_env` for signing credentials.

### 2. Matching
- Rules are checked in file order and the **first match wins**; with no match, the default target is used. Every predicate given must match; an omitted predicate matches anything. Matching is exact and case-sensitive.
- **One target per action** (no fan-out), so the same action is never sent to two venues by accident. An entry and its exits are several actions: with real orders take `side` alone, which holds them together ([1. Configuration](#1-configuration)).
- Selectors:
  - **B1:** `order_id` (the `strategy.entry` / `strategy.exit` / `strategy.order` id, or the name of a close as in the table [above](#durable-orders-and-recovery)), `kind` (`entry` / `exit`) and `side` (the position side: long / short). These are available today.
  - **B2 (planned):** `alert_message` and `kind: "close"`. These need a small additive engine + codegen extension that carries Pine's `alert_message` and a distinct close provenance with each action. Until a strategy library provides it, a rule using these selectors is refused at startup, never guessed.

### 3. Webhooks are optional
- Every action is always committed to the runner's ledger first.
- `"target": null`, in a rule or as `default_target`, means journal-only: the action is recorded but sent nowhere. In a rule write it by `side`, so that an entry and its exits stay back together.
- A runner with no webhook configured runs fully journal-only.
- Programs that do not want HTTP read the actions from the ledger with `pineforge-live actions --ledger L --after <n> [--follow]`, which prints one JSON action per line. `<n>` is the place of the last line that the program has had from this ledger, 1 for its first line, and 0 if the program has had none. **Let the program write that number down after each line: started again with 0 it gets every order of the run once more. A new ledger counts from 1 again: there the program starts with 0, for with the old number the first orders of the new run never reach it, and nothing says so** ([Begin a run anew](#begin-a-run-anew)). What has come while the program stood still it gets at once, however late that is: if that is too late for real orders, begin the run anew. What [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) says to a receiver, under "Orders that leave at one moment, in their order", holds for such a program, too. This serves the hosted app and self-hosted scripts.
- `actions`, `status` and `report` accept optional `--deployment <id>` and compare it with the ledger's deployment identity. `redeliver` requires `--deployment <id>`; without `--control-dir` it is offline and requires stopping the runner. With that flag it submits to the running worker's [control directory](#live-redelivery-control-files).

### 4. Payload `pineforge-native-order-action/v2`
- It keeps all of v1's fields: event, event_id, deployment, strategy, symbol, timeframe, sequence, timestamp, bar_index, order id/comment, buy/sell, leg, contracts, price, reduce_only, entry_incarnation.
- It adds `target_id`, `delivery_id`, `order.kind` and `order.side`. `order.alert_message` is added only where B2 provides it.
- The routing decision and the payload bytes are fixed when the action is committed. A restart never re-routes queued actions under changed rules.
- Rotating a secret changes only the signature.

### 5. Delivery: alert-like, never blocking
- **Send once, in commit order.** Each action is committed to the ledger first, then POSTed in commit order when its target has capacity.
- **Configurable, validated at startup.** The `delivery` block sets `max_in_flight`, `connect_timeout_ms`, `total_timeout_ms`, `transport_retries` and `retry_backoff_ms`. The defaults are the numbers below, and any omitted key takes its default.
- **Computation never blocks on HTTP.** Up to 8 requests per target can be in flight. Each request has a 2 s connect timeout and a 5 s total timeout. Requests can complete out of order: receivers order by `sequence`.
- **Saturation.** An action whose target is at its in-flight limit remains durably unsent until that target has a slot. It never blocks computation or another target. Waiting actions start in commit order, ahead of due transport retries.
- **Errors are shown, then sending continues.** When the receiver answers non-2xx, or the request times out or cannot connect, the runner:
  - records the result as an append-only delivery-log row;
  - updates that target's status (last error, redacted; failure count; time of last success);
  - writes one structured log line;
  - and goes on with the next actions. A failed action never parks newer actions behind its retries.
- **Bounded transport retries.** A connection failure, a timeout before any response, or a reset is retried at most 2 times, after 1 s and then 2 s. The retries run beside newer actions and never delay them. An HTTP error response (any non-2xx, redirects included) is final, so it is shown and not retried.
- **Nothing is lost.** Every action and every delivery result stays in the ledger. `pineforge-live redeliver --ledger L --deployment D --target T [--from N] [--failed-only]` re-sends selected actions in commit order, with the same `delivery_id`, and records each new attempt. N is the global action ordinal; deployment D must match `metadata.identity`. Offline redelivery refuses while the runner owns the ledger, counts selected/delivered/failed/pending, exits 2 for selected failed/pending actions, and reads only the selected target's secret. Add `--control-dir PATH` for [live submission](#live-redelivery-control-files). `pineforge-live actions --follow` streams every committed action, whatever happened to its delivery. **Without `--failed-only` it sends every action of the run again, from the first one on, also those that the receiver has taken.**
- **Restart.** After the usual replay verification, an action that was committed but has no delivery result yet (the process died before sending, or mid-request) is sent once, however late that is; one that was mid-request may have arrived before. An action whose delivery failed is not re-sent automatically; `redeliver` does that, [for one kind of receiver](#live-redelivery-control-files). **With real orders read step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810) before you start a run again:** it says when to go on, and when to begin anew instead.
- **End of input.** At the end of its input the runner sends every action it has committed before it exits, so a run that ends normally never exits 0 with its last action unsent. Only a signal, the storage budget or a fatal error can leave actions unsent; they go out on restart, however late that is.
- **Acceptance order after redelivery.** A later action can be accepted before an earlier action whose first attempt failed finally and which is explicitly redelivered later. Each redelivery selection is sent in commit order; global first-acceptance order is not guaranteed across these selections. Receivers still deduplicate by `delivery_id` and use action `sequence` for logical ordering.
- **Fatal exit:** delivery drains without retries for at most one `total_timeout_ms` in total, regardless of targets or action count. The final error reports actions with no delivery result and gives `pineforge-live redeliver --ledger L --deployment D --target T` guidance. **Don't type that command as it stands: without `--failed-only` it sends the whole run again.** Start the run again on the same ledger instead, if it isn't too late for them (step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)): those actions are sent then. One that was on its way when the run ended may have arrived, and it comes a second time: your program has to leave out a number that it has had. An action whose attempt has failed before the exit isn't among them and isn't sent again by itself. If your receiver is one of those [for whom the command is](#live-redelivery-control-files), send it with `--failed-only --from N` first (for any other receiver [begin the run anew](#begin-a-run-anew)); N is its place in the list of `pineforge-live actions --ledger L --after 0`, 1 for the first line (without `--order-events` that is its `sequence`), and every failed one behind it leaves with it. **Without `--from` every failed order since the run began leaves, also those that you have settled by hand.** SIGINT/SIGTERM promptly cancel delivery, including EOF drain and redelivery, and exit 0; see [service operation](#service-operation).
- **Status:** `pineforge-live status --ledger L [--deployment D]` prints a consistent read snapshot as JSON, per target: sent, failed, unsent (committed actions with no delivery result), last success, last error (redacted), last attempt. Unsent actions are sent when the run goes on; failed ones aren't: "Fatal exit" above says what to do about them. Never leave `--failed-only` out: the command then sends every action of the run again.
- **Audit (closes audit finding F11):** every attempt is a new delivery-log row: target, delivery_id, attempt, start/end time, HTTP status or error class. Nothing is updated in place.

### 6. Idempotency and security
- `delivery_id` = SHA-256 of `{"event_id","target_id"}`, sent as `Idempotency-Key`; the original `event_id` goes in `X-PineForge-Event-Id`. Both are stable across retries and restarts.
- Receivers must deduplicate on `delivery_id` and answer 2xx only after accepting the action.
- A receiver can get the same request more than once: a transport retry, a restart after a mid-request stop, `redeliver`, or libcurl replay of a POST on a reused connection can repeat a request, so receivers must deduplicate on its stable `Idempotency-Key`. Retries are finite, and a failed action is not re-sent automatically; this is not a never-lost delivery guarantee.
- Each target signs with its own `X-PineForge-Signature: sha256=<HMAC-SHA256 of the exact body>`.

#### Validation and ledger compatibility

Target names contain 1..128 identifier characters (letters, digits, `_`, `.`,
`:` or `-`). A file supports at most 128 targets and 4096 rules. Environment
variable names must be valid identifiers, not literal secrets. Every named
target requires `url` and `secret_env`; the legacy CLI may omit signing.

`max_in_flight` is an integer in 1..1024. Timeouts are integer milliseconds in
1..300000, with connect timeout no greater than total timeout. Retries are
0..2. Backoffs are an array of at most two integer delays in 1..300000 ms,
with a delay for each enabled retry. Omitting a key uses its documented default.
An action at a target whose in-flight limit is reached stays durable and
unsent until that target has a slot; it never blocks computation or another
target. New actions take priority over due transport retries.

The routing file bytes join deployment identity. Restore the original file
or choose [a new ledger](#begin-a-run-anew) after any routing configuration change. If you restore
it, decide by step 6 of [the list on live runs](https://github.com/pineforge-4pass/pineforge-engine/issues/1810)
whether the run is to go on: what it missed meanwhile leaves at once. Secrets are
read from the environment at startup, so rotating their values does not
change deployment identity or payload bytes.

The phase-A schema-1 ledger receives additive `event_routes`,
`routing_configuration` and `delivery_log` tables. Existing event IDs, payloads,
input records and acknowledged flags are not rewritten. Old acknowledged
events remain delivered; old unacknowledged events with no new delivery result
are sent once after replay. Old v1 events retain `Idempotency-Key = event_id`.

Each attempt appends a `started` row before HTTP and a `completed` row with
its result afterwards, sharing the attempt number and start time. Interrupted
attempts therefore remain visible without mutating a row. SQLite triggers
refuse updates or deletions of delivery-log rows. The main thread and the
single delivery worker serialize database operations; no database lock is
held during HTTP. Only the main thread accesses the strategy. No delivery
worker starts in fully journal-only mode. Delivery scans advance an in-memory
low-water ledger ordinal using constant-size statements, never rescanning old
journal-only or failed actions during normal delivery. Proxy environment values
are captured once on the main thread and supplied explicitly to libcurl handles.
The system libcurl, SQLite, libc and resolver are not instrumented by TSan;
resolver/library environment access beyond proxy settings remains outside its coverage.

`status` reports `targets`, including targets with no attempts. `sent` counts
successful attempts (including previously acknowledged v1 events), `failed`
counts failed attempts, and timestamps are epoch milliseconds. `last_error`
contains only a fixed category, HTTP status and time, never receiver response
text or a URL. `actions --after N` is exclusive; `redeliver --from N` is
inclusive. Both count the lines that `actions --after 0` prints; only without
`--order-events` is that the same as an action's `sequence`. `--failed-only` selects actions
whose latest completed attempt failed, not successful or never-attempted
actions. Redelivery reads target endpoints and environment variable names
from the ledger; it cannot change an action’s target.

The legacy `--max-attempts` option remains accepted; when explicitly supplied
without a routes file, it caps transport retries to `min(2, N-1)`. HTTP errors
are always final. Delivery failures do not stop feed computation or change
the run exit status; they are reported in stderr, the audit log and status.

## Delta-v2 report stream

`run --report-jsonl=delta-v2` opts into `pineforge-native-report-delta/v2`.
Plain `--report-jsonl`, explicit `full`, and `delta` retain their existing
formats and bytes. There is one `kind:"input"` record per newly committed
message, with no warmup or replay records. Each line starts with integer
`input_cursor`; its remaining keys are canonical:

```json
{"input_cursor":1,"arrays":{},"fields":{"input_cursor":1},"kind":"input","ratios":{"as_of_input":1,"chart_timezone":"UTC","exact":true},"schema_version":"pineforge-native-report-delta/v2"}
```

The example illustrates the envelope; actual records carry their changes.
`fields` recursively merges scalar/object changes; an absent field is
unchanged and JSON null is an explicit null. The seven report arrays never
appear in `fields`. `arrays` uses the names `closed_trades`, `trades`,
`equity_curve`, `security_diag`, `trace`, `trace_names`, `broker_state_hash`.
Each present entry is `{"offset":k,"items":[...]}` and replaces the complete
suffix from `k`, including truncation. `k` cannot exceed the preceding length.
Unchanged arrays and unchanged leading suffix items are omitted. `closed_trades`
belongs at the document root; the other arrays belong under `report`.

Every v2 record carries `ratios.as_of_input`, the cursor where the four
Sharpe/Sortino values were computed. This control metadata stays outside the
cumulative document; `ratios.exact` states whether it equals this record's
cursor, and `ratios.chart_timezone` is constant for the deployment. An empty chart clock is reported as UTC in this metadata.
This change delivers the change-only envelope, with bounded emitted bytes and
serialized rows per input on the 10,000/100,000-input work populations.
Ratio scheduling is a separate later change. The existing `--ratio-interval`
policy remains: its default computes exact ratios at every input, and a larger
positive interval can produce stale ratios between computations.
Whole-curve ratio passes remain. The equity curve stays in memory, unless
`--native-event-retention window` or `--process-memory-limit` moves it to a file.

If EOF, shutdown or a storage stop reveals a stale last committed cursor,
the stream emits at most one `kind:"final"` patch at that same cursor. It has
no array changes or new input/action, and refreshes only changed ratio fields.
The refresh reads the retained committed report, including after an advanced
input was refused. A known finite-feed final input refreshes before commit,
so it needs no duplicate terminal record. The operational summary still ends
the stream and has no delta schema identifier.

Bootstrap with `report --delta-base --ledger PATH --at-input C`. It returns
`pineforge-native-report-base/v2`, with first member `input_cursor:C`, then
canonical `document`, `ratios`, `schema_version` members. It preserves raw
stored ratios; ordinary `report` refreshes exact ratios. Apply the next input
at C+1, permitting only a terminal `final` at the current cursor. A cursor gap
or regression requires another base. The base option currently requires v2
rows, which record the ratio clock; a legacy exact report does not supply it.
`--verify-full` also works with the base and retains full-chain verification.

The stored report payload is this v2 object without the first transport
`input_cursor` member. `fields.input_cursor` still updates the cumulative
document. Tables, columns, schema version and checkpoint layout do not change.
Use a v2-aware runner for these report rows and replay with the same format
and ratio interval. Existing readers do not understand the new payload;
an unchanged database schema does not guarantee an old reader will refuse it.

## Ledger disk observations

`run --ledger-warn-free-fraction F` and `status --ledger-warn-free-fraction F`
accept finite `0 < F <= 1`; the default is **0.8**, defined once in
`kDefaultLedgerWarnFreeFraction` in `ledger_observability.hpp`. This parameter
is transient and does not change deployment identity or persistent settings.
The default ledger allowance remains unlimited.

The service status file reports `metrics.ledger_storage`; the read-only
`status` command reports the same object at `ledger_storage`:

| Member | Measurement |
|---|---|
| `used_bytes` | Current database file size plus WAL file size; an absent WAL counts as zero. |
| `bytes_per_input` | `used_bytes / committed inputs`, including existing ledger overhead; null with no inputs. |
| `free_disk_bytes` | Space available to this process on the ledger's filesystem. |
| `growth_bytes_per_second` | Positive net footprint growth divided by elapsed steady-clock seconds since recovery finished for this invocation. |
| `seconds_to_disk_exhaustion` | Available free disk divided by that measured growth rate. |
| `warn_free_fraction` | The effective operator parameter. |
| `state` | `WARNING` when `used_bytes >= F * free_disk_bytes`; otherwise `OK`, or `UNKNOWN` if measurement failed. |
| `growth_start_bytes`, `growth_elapsed_seconds` | The measurement baseline and elapsed interval. |

The rate and projection are null without a positive measured growth interval.
A one-shot `status` has no running interval and reports null rate/projection.
Filesystem measurement errors produce null figures and `UNKNOWN`. Growth is
a running average for this invocation; WAL reuse and checkpointing can reduce
net file growth, and future input rates or row sizes can change the projection.
The comparison uses currently free disk, not total disk capacity.

`WARNING` forces status publication but leaves `ready`, all readiness predicates,
input admission, delivery and exit status unchanged. It never stops the runner.
The existing `ledger_bytes` metric and explicit `--max-ledger-bytes` admission
continue to include SHM; the new advisory footprint uses database plus WAL.
No database cache, WAL or ledger size limit is introduced by these observations.
