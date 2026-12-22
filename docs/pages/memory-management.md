# Memory management {#memory_management}

@tableofcontents

This page tells a host how much memory a run can use, which part of it is
bounded, and which part grows with the bars, the trades or the open orders of
the strategy it runs. Figures are engine constants, documented admission
policy values, or formulas evaluated by hand from the sources named. None is
an RSS measurement unless the text says it was measured. A figure that was not measured says so in its
row.

## Set one memory limit for a run {#memory_total}

Pass a whole number of bytes to `pineforge-run --memory-limit BYTES`, `run_json.py --memory-limit BYTES` or
`pineforge-live run --memory-limit BYTES`. All three also read
`PINEFORGE_MEMORY_LIMIT_BYTES`. The flag wins. Use the environment variable
with the release entry point. Write decimal digits without a sign, separators
or unit suffix. A runtime that does not support the setting refuses the run.

From C, set the total before starting the batch or stream. For example:

```c
pf_cache_policy_entry_v1 entry = {PF_CACHE_KIND_TOTAL_MEMORY, 0, 67108864};
pf_cache_policy_v1 policy = {sizeof(policy), 1, 1, &entry, {0, 0}};
int status = strategy_set_cache_policy_v1(strategy, &policy);
```

Check `status` before running. The smallest total is **437,888 bytes**.
An explicit store size in the same descriptor takes precedence and is
deducted first. If the total is too small, `setting_rejected` gives
`input="cache_policy"`, `reason="value_below_minimum"` and `minimum_bytes`
as decimal digits. Use that number for the same set of entries. The engine
reserves each minimum and gives every store the same share of the rest, up to
its default size. Omit the total to use the individual defaults below.

The limit covers the run's store windows together: order and fill history,
trade and account rows, the equity curve, state hashes, report construction
buffers, output and trace rows, request and calendar caches, script history, container caches and the shared
scratch pages. Overflow goes to local scratch storage and is read back when
needed. This can slow the run. It does not shorten history, cap orders or
trades, or change results, state hashes or continuation data. Results are the
same with every limit; a small limit takes longer (the smallest took 24 seconds
where the run without a limit took 8).

A limit higher than the default lets the stores use more memory than without a
limit: with ten symbols, 215 MB under a limit of 1 GiB, 115 MB without one. Set
it to what you want to spend, not as high as possible.

The limit covers the engine's own stores. The price bars, the program itself,
waiting orders, open positions and the script's own lists come on top, so the
process uses more than this number. Allow as well for fixed work buffers, up
to 64 KiB of settings changed during a live stream, pages the caller reads
from a mapped report, arrays of a second report held at the same time and one
oversized row.

The container compiles the strategy first, and that needs about 700 MB,
whatever limit is set for the run. Give it 1 GB or more.

With binary files one bar of another symbol costs the process about 64 bytes,
and each symbol about 2 MB more. CSV files need more while they are read,
because each one is read whole. Measured with ten symbols of 200,000 bars:
`pineforge-run` 162 MB with binary files and 199 MB with CSV, `run_json.py`
207 MB and 291 MB.

The first report of a live run holds every trade closed before the start for a
moment, about 10 KB each: 10,000 trades take about 100 MB. Later reports cover
only new trades. A script that builds a new session text on every bar keeps
about 13 KB for each different text until the next run. These two figures are
counted from the code, not measured.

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
| `time_work_bytes` | 4,096 | Each of two buffers for a marked time pattern and its result. Larger patterns render one directive at a time and stream wide padding. |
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
| Process heap | The live orders and lots, the resident windows of the stores below, the resident parts of the strategy's containers (including map handles and their read caches), and report rows that fit their allowance | See [what scales with what](#memory_scaling) |
| Scratch backing | The spilled part of the trade ledger, the command journals, the order book, the id tables, the report chain and the default script store for Pine maps. Without an arena these are unlinked files in a writable, disk-backed directory (`TMPDIR`, else `/tmp`; a tmpfs is refused). In the jailed profile they live in the inherited arena (descriptor 5, a sealed memfd), which the host charges as memory | The run's own counts (including bars, closed trades, distinct ids, successor rows and map entries) |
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
a scratch writer (`equity_curve_` src/engine_report.cpp:1886-1889), keeping an editable
tail for reporting (`fill_report_sink_metrics_section`
src/engine_report.cpp:2175-2187).
The writer batches **2,730 points of 24 B**, within a **64 KiB** window
(`kScratchWindowPoints` src/report_scratch.hpp:20-22;
`ScratchCurveWriter::State` src/report_scratch.cpp:160-168).
Metrics re-read scratch through 24-byte point-cache lines plus one fixed 65,520-byte block workspace, included in `cache_control_bytes()`
(`compute_report_sink_metrics` src/engine_report.cpp:2150-2165;
`ScratchCurveWindow::State` src/report_scratch.cpp:278-335); backing misses adjacent to the previous lookup fill aligned blocks of up to 2,730 points; other backing misses and bypasses read one point.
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
(`write_trailer` at `src/report_sink_writer.cpp:750`).

The default **unjailed** `run_json` route, with a sink-capable module,
installs a temporary path sink (`_new_report_sink`
docker/run_json.py:6748; `_ReportSink` docker/run_json.py:7383).
The full equity curve is **not resident**: with disk scratch and no arena
attached, its resident equity-curve buffers are **O(1) in bars**.
Binary curve scratch on **disk** still costs **24 B per script bar**
(`flush` src/report_scratch.cpp:235-242):
**6 MiB at 262,144 bars** and **48 MiB at 2,097,152 bars**, calculated payload
sizes excluding other scratch and output.
The sink's `E` output and the default route's JSON artifact also grow with
the bar count: `_build_sink_report` docker/run_json.py:8870 supplies lazy
record arrays, and `_prepare_stream_report` docker/run_json.py:8665
serializes them to a temporary artifact. The final artifact's aligned I/O
window is fixed at **1 MiB** (`report_window` docker/run_json.py:8262;
`_json_temporary` docker/run_json.py:8669-8670).
Columns and spools select **1 MiB** or **64 KiB** windows from the per-run
budget below; the sink reader keeps its **64 KiB** window
(`_BoundedJSONFile.window` docker/run_json.py:7968;
`_UncachedSinkFile` docker/run_json.py:8175-8177;
`_JSONColumn` docker/run_json.py:8289).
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
no bar or trade term. It replaces the earlier 65,520-byte figure.
The test that checks the resident claim runs with a fixed minimal table
admission (one entry per table); the default bounded-memory table manifest,
which sizes the id tables from the bar count, is outside this claim.

Whenever a scratch arena is attached (a **jailed run with `--report-sink-fd`**
always, and any other run that inherits one), curve scratch instead consumes
the **RAM-backed arena**, so those same **24 B per script bar are memory**.
The fd setter attaches the arena (`attach_from_environment`
src/engine_report.cpp:1747), and `ScratchFile::open`
include/pineforge/detail/scratch_file.hpp:719-728 selects it.
Linux jailed admission requires sealed memfd backing
(`strategy_require_report_scratch_arena_v1` src/c_abi.cpp:1643).
The hosting wrapper supplies `PF_SCRATCH_ARENA_BYTES`
src/scratch_arena.cpp:401-402.
The engine never resizes that backing (the sizing comment above `ScratchArena`
include/pineforge/detail/scratch_arena.hpp:82-121).
Arena allocation rounds to **1 MiB chunks**
(`kChunkBytes` include/pineforge/detail/scratch_arena.hpp:123;
`grow` src/scratch_arena.cpp:313-325); metadata and other stores are additional.
Bounded mapping windows do not remove that arena memory cost.
Exhaustion fails closed with typed `report_sink_failed`
(`ReportScratchIoError` include/pineforge/detail/scratch_arena.hpp:16-21),
reason `arena_exhausted` src/scratch_arena.cpp:250-254.
There is no RAM fallback (the comment on `ScratchFile`
include/pineforge/detail/scratch_file.hpp:486-490).

A **jailed run without `--report-sink-fd` has no sink at all**:
`_new_report_sink` docker/run_json.py:6746-6767 returns `None`, so it retains
the native curve and owning FULL report copy described above. It also builds
the whole report text in memory before writing stdout, and that text is the
largest per-bar term of this route. It is held as UTF-8 bytes: about one byte
of resident text per output byte, plus bounded encoding and read-back buffers
(it used to be held as a string of four-byte characters, about five bytes per
output byte). Measured at 8,000,000 bars (kernel peak RSS slope, stdout
byte-equal): 191.0 B per bar for a module with 63 B per bar of stdout and
289.7 B per bar for one with 144 B per bar of stdout, down from 363.0 and
767.4 B per bar; the remainder of those slopes is not decomposed here. This is
`O(output)`: it is the report the caller asked for.
**"O(1) in bars" is not claimed for the jailed arena or the sink-off path.**
These report bounds also exclude input mappings, strategy histories and the
other stores listed on this page.

The native live runner, run with `--native-event-retention window`, keeps
neither its report's equity curve nor its settled report rows in memory in
proportion to the inputs it has processed. The bound is opt-in: by default a
module configured with `--native-config` keeps the whole event record its
configuration declares, as 1.13.0 did, and grows with the inputs.
Pass `--native-event-retention window` to keep memory bounded.
For a module with the matching engine-layout
stamp, every mode (the default stream included, and a run without JSONL
output) holds the scalar members of the cumulative JSON document and the rows
of the newest input. Rows that a later input can no longer change are
serialized once and appended to anonymous files beside the ledger
(`SpooledReportArray` runner/report_spool.hpp:296), and a `--report-jsonl` line
is written to stdout from those files (`write_cumulative_line`
runner/main.cpp:1128) instead of being rebuilt from a retained document. With
`--native-event-retention window` only, the
curve for the exact ratios is the engine's binary curve scratch file, read
through one 64 KiB window, and the points the reader has taken leave the
engine's own vector as well (`LiveReportAccumulator` src/live_report.hpp:30);
a default run keeps that curve in memory, as 1.13.0 did, and creates no curve
scratch file.
`--native-event-retention window` keeps only the unread window of the
kernel's event record (`keep_live_event_window` src/live_report.hpp:67);
without the option the runner does not call it and the configuration's whole
record stands. The run spec and every hash are the same either way;
`commands` keeps the whole command journal and every account row, and `full`
keeps every event, both growing with the inputs processed. Under the window a
polling host loses no command it acknowledges, and keeps no driver point or
account row; every event let go unread is counted per kind by
`native_events_dropped` (C: `strategy_native_events_dropped_v1`).
A report checkpoint above 512 inputs, and every checkpoint of a run with
`--native-event-retention window`, is folded through the same spooled arrays
(`fold_full_report` runner/store.cpp:368), reading every report row from
cursor 0 where 1.13.0 started from the nearest earlier checkpoint; at the
boundaries K, 2K, 4K, ... the checkpoints up to 2^m·K read (2^(m+1) − 1)·K
rows in all, less than twice the last boundary's cursor. With `--native-event-retention
window` (`LedgerOptions::stream_large_checkpoints`), a payload above the 1 MiB
JSON frame is written into its row in pieces, at any cursor
(`write_report_checkpoint` runner/store.cpp:490) and stored as a BLOB with the
same bytes; under a ledger
byte budget that write is admitted whole first and then lets SQLite spill its
pages, so it does not wait in memory for its commit. Without the option the
payload is built as one string and stored as TEXT, as in 1.13.0. The ledger's
schema is unchanged (the column is declared `TEXT` and SQLite keeps each
value's own type), so `CAST(payload AS TEXT)` reads a BLOB payload as text.
The spooling, the checkpoint fold from cursor 0 and the settled rows'
memory-filesystem warning apply without any option for a module with the
stamp; the curve scratch file, the release of the engine's curve points (only
in a realtime stream) and the curve's memory-filesystem warning apply only
with `--native-event-retention window`. What grows with the run is on disk:
the ledger, the serialized settled rows (about the size of one cumulative
report) and, with `window`, **24 B per report point** of curve scratch.
`--max-ledger-bytes` does not count the spool files or the curve scratch. The
engine's own scratch files (the spilled part of its trade ledger and its
command journals, among others) are not beside the ledger: they are unlinked
files in `TMPDIR`, or in `/tmp` when it is unset, so `TMPDIR` needs a
disk-backed directory with room for them (see [What you can
set](@ref memory_controls)).

A spool write that returns an error (a full disk, an exceeded quota, an I/O error), or that would take the file past the process's per-file size limit (`ulimit -f`, RLIMIT_FSIZE; read before the write, so a spool never raises SIGXFSZ), does
not stop the run: `ReportSpool` (runner/report_spool.hpp) keeps the bytes it could
not write, and every later one, in memory behind the bytes already in its file,
at the same offsets, and the runner prints one `warning:` line naming the
cause. The report bytes stay the same; from then on the settled rows grow in
memory as in 1.13.0, in every mode, `--native-event-retention window`
included. A checkpoint fold falls back the same way. The ledger and the curve scratch file are not covered: a write of either past such a limit ends the process with SIGXFSZ unless the process ignores that signal (the ledger's does so in 1.13.0), and a failed write of the curve scratch file (written only with `window`) ends the run with exit status 1 before the input commits, and a restart replays the ledger; this is the `window` contract. A read error of a spool file (the files the cumulative `--report-jsonl` lines are written from; `cumulative report spool read failed`) is not covered either and cannot fall back, since the bytes are only in the file: it ends the run with exit status 1 after the input is durable, and a restart replays the ledger (1.13.0 read no such files).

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
tests/test_native_live_report_cli.cpp:1260). The row drives the real runner's
default cumulative stream and default ratio interval, with
`--native-event-retention window`, on seeded inputs, on a
native test host that records one equity point per bar, at the sizes of
`PINEFORGE_REPORT_MEMORY_SIZES` (strictly ascending, at least two; the default
is 1,000, 10,000 and 30,000 inputs, bounded by the report bytes the row
reads, 2.67 GB measured at 10,000 inputs and about 24 GB at 30,000 by the
square of the input count; `PINEFORGE_REPORT_MEMORY_SIZES=1000,10000,100000`
runs the full-size proof: measured on 2026-11-19 on a 128-core host with this
change's sources, Release, it read 268.6 GB of report lines and took 4,577 s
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
`test_native_live_report_memory_budgeted` runs the same row under a finite
`--max-ledger-bytes`; both carry the ctest label `memory-flat`.
The time of one input is not flat, and cannot be while the bytes stay the
same: each cumulative line repeats every row so far, and the default exact
ratios walk the whole curve at every input.

For the plain `.bin` input route the input file is mapped, 48 B per bar of file
payload (`_map_bar_file` docker/run_json.py:3026), and the touched pages
count toward resident size as the run reads them. A read of the source sites
in `load_bars_bin` (docker/run_json.py:3120) finds no further per-bar copy of the chart, but
this page publishes no measured figure for the route and does not give the
reading as a bound; the sink and arena paragraphs above govern the report
bytes.

The sink-off jailed route buffers the whole report text before writing to
stdout, so a serialization error publishes no partial report
(`_prepare_report_json`, `docker/run_json.py:8748`; publication in
`_write_report`, `docker/run_json.py:5468`). Its UTF-8 byte buffer uses about
one byte of resident text per output byte, plus bounded encoding and
read-back buffers, on top of the input mapping and the engine's storage:
this is `O(output)` memory for the report the caller requested. Passing
`--report-sink-fd` selects the fd sink before the jailed no-sink fallback
(`_new_report_sink`, `docker/run_json.py:6748`), avoiding the full report-text
buffer; stdout then buffers only the bounded summary.

## The report-sink descriptor: what a caller passes and what it gets {#memory_sink_fd}

This section is for a host that starts the release container (or `docker/run_json.py`) and reads the
report from an inherited descriptor instead of a file. It states what the engine tree guarantees. A
statement the tree does not settle says so.

**Which image has it.** The environment variable `PINEFORGE_REPORT_SINK_FD` is read by the release
entrypoint only from engine 1.8.0 on (`docker/entrypoint.sh:904`).
On a 1.7.0 image the entrypoint forwards no sink descriptor (the v1.7.0 `docker/entrypoint.sh` has no
such line): the variable is ignored without an error and the run produces its report as it does without
the variable. The flag
`--report-sink-fd N` of `docker/run_json.py` exists in both, so on 1.7.0 only a direct exec of
`run_json.py` can use the descriptor. The hub image runs `/opt/pineforge/entrypoint-dispatch.sh`, which
passes every argument that is not `hpo` to `/opt/pineforge/bin/entrypoint.sh`, the same file as
`docker/entrypoint.sh` (this is read from the hub repository, not from this tree). A caller cannot tell the sink support from a version string alone. The probe that
decides it is `grep -c REPORT_SINK_FD /opt/pineforge/bin/entrypoint.sh` (0 on 1.7.0, 1 from 1.8.0), or
the sha256 of that file against the release's `HARNESS-SHA256SUMS`. After a run, a descriptor that
received no header line, with the trade and equity arrays on stdout, means the variable was ignored.
`run_json.py --capabilities-json` (`_capabilities_main` at `docker/run_json.py:5551`) carries no
report-sink key, so it is not a probe.

The historical grep counts above do not identify newer builds: the build manifest also
mentions the variable (`docker/entrypoint.sh:253`). On those builds, check that the
entrypoint actually passes `--report-sink-fd` (`docker/entrypoint.sh:904`), or compare
the installed file with the release checksum.

**What the caller passes.** A descriptor number N, open for writing in the process that executes the
entrypoint: a FIFO or an `AF_UNIX` stream socket. N is from 3 through `INT_MAX` and is not 5. A request
that breaks any rule below fails at argument validation, before any bar is read, as one failure line on
stdout with code `run_request_invalid` and exit status 2 (`_validate_sink_options` at
`docker/run_json.py:6702`):

| Refused | Why |
| --- | --- |
| N below 3 or above `INT_MAX` | outside the range |
| a value that is not an integer, an empty string included | the option is an integer option (`--report-sink-fd` at `docker/run_json.py:5966`), so the argument parser refuses it with the same code and exit status |
| N = 5 | the engine's scratch arena owns descriptor 5 (`PF_SCRATCH_ARENA_FD`) |
| together with `--report-sink PATH` | the file sink and the descriptor sink are exclusive |
| together with `--bench` or `--validate-window-only` | the descriptor carries one run's stream |
| N equal to `--run-phase-fd` | two streams on one descriptor (the release entrypoint never forwards `--run-phase-fd`) |
| `--report-sink-format 2` | the descriptor route writes format 1 only |

Through the release entrypoint a set value is forwarded as it stands, an empty string included, and
`run_json.py` applies the rules above. Whether the descriptor survives the entrypoint and dispatch `exec`
chain of a built 1.8.0 image is a property of the image, not of this tree; it needs a run in the built
image to confirm.

**Which numbers are free.** 0, 1 and 2 are stdio and 5 is the arena. The engine reserves no other
number: in particular 6 is not reserved. A host that gives 6 to its own sink and also passes 6 as the
`--progress-fd` of the HPO command line has chosen the same number twice, and the engine will not catch
it.

**Route.** The descriptor sink is chosen before the jailed check, so a jailed run that is given the
descriptor uses it (`_new_report_sink` at `docker/run_json.py:6746-6767`). A strategy library without the five descriptor-sink
symbols fails with the typed `symbol_missing` reason (same lines).

**What is written to the descriptor.** The `pf-report-sink/v1` stream described in [Report
schema](@ref report_schema): newline-delimited JSON, each line at most 1 MiB (`MAX_LINE_BYTES`,
`docker/pf_sink.py:31`), one header line, then equity (`E`) and trade (`T`) records, and when requested
the `O`, `V`, `K`, `X` and `H` records, then one trailer line
`{"trailer":"pf-report-sink","version":1,"counts":{...},"sha256":"..."}`. The sha256 covers the header
and every data line with its LF, not the trailer. The writer and the header are byte-identical in v1.7.0
and at main. `run_json.py` closes the descriptor after the run through the `close` method of `_InheritedSinkFd`
(`docker/run_json.py:6789-6803`), so a reader sees EOF.

**What stdout carries.** Only the bounded summary document: about 9 KB in the measured runs (9,274 bytes
at 2 M bars), with no trade or equity array. Do not use it to verify the stream: the stdout summary of a
measured jailed descriptor run carried no sha256 of the stream, so a caller has nothing there to compare
the trailer against.

The process entry reserves the caller's original stdout as a private report descriptor before argument parsing or
strategy loading (`_ReportOutput` at `docker/run_json.py:9221`; `_host_main` at
`docker/run_json.py:9426`). It redirects native fd 1 to fd 2, and writes the summary and every typed
failure through the saved descriptor. The native stream N stays on the descriptor supplied by the caller.
Isolation holds only when the harness keeps stdout and stderr separate. If they name the same file
(for example, with `2>&1`), the host writes one stderr line,
`report channel not isolated: stdout and stderr are the same file`, and continues the run and report
publication through the saved descriptor.
The host refuses a report descriptor that shares a number or open file with N, the phase descriptor, or
arena fd 5, using `run_request_invalid` (`_validate_report_fd_separation` at
`docker/run_json.py:9388`). The library can write the saved descriptor because it runs in this process.
The descriptor is non-inheritable, so exec'd children do not get it. Code that deliberately writes
through that file description can still affect the report. This transport arrangement isolates
ordinary native fd 1 output when the streams stay separate; it is not a security boundary.

Imported library calls write reports and failures to the current Python stdout without reserving or
redirecting descriptors (`_report_output` at `docker/run_json.py:9343`). Each call to the library entry
gets its own publication guard, so repeated runs remain independent (`_LibraryReportRun` at
`docker/run_json.py:9200`).

**When the report is complete.** The verified trailer is the completion marker, and EOF alone is not.
Read every record as provisional until the trailer's counts and sha256 equal what the reader counted and
hashed. The reader `SinkReader` in
`docker/pf_sink.py` does this check: its `_finish` rejects a count or sha256 mismatch and bytes
after the trailer (`SinkReader._finish` at `docker/pf_sink.py:401-419`), and a stream that ends without a
trailer raises `missing header or trailer`.

**When it fails.** A failure of `run_json.py` itself is one failure line on the reserved report channel
and exit status 1
(2 for the refusals above). The separate sink finalizer tool,
`docker/pineforge_sink_finalize.py`, has its own exit statuses: 0 complete and verified, 2 usage error,
3 malformed stream or host-profile refusal, 4 verification failure, 5 input or output failure, 6 end of input without a
trailer, 7 internal error, 8 `sink_exhausted` (the stream exceeds `--max-bytes`;
`sink_exhausted` at `docker/pineforge_sink_finalize.py:115-123`). Its output is provisional until
exit 0, and a consumer must discard everything it received on exit 3 to 8 (`PROVISIONAL` at
`docker/pineforge_sink_finalize.py:24-26`). The failure catalog maps exit 8 to `report_sink_failed`
with `reason` `sink_exhausted` (`sink_exhausted` at `docker/run_failure_codes.json:1253`). A sink failure carries code `report_sink_failed` and a `reason`
from the closed list of the catalog (`report_sink_failed` at `docker/run_failure_codes.json:1193`):
`arena_exhausted`, `arena_io`, `arena_backing`, `scratch_io`, `sink_io`, `sink_peer_closed` and
`sink_exhausted`. Only some reasons carry sizes: `arena_exhausted` carries `high_water_bytes`,
`arena_bytes`, `claimed_bytes`, `store` and `needed_bytes_lower_bound`, `sink_exhausted` carries
`sink_bytes` and `cap_bytes`, and every other reason carries `reason` alone, a closed reader included.
A write error while `run_json.py` prepares the report in scratch is raised as `RunFailure` with
`scratch_io` (`docker/run_json.py:8681-8682`); it is not a write to the descriptor. `sink_peer_closed` is also raised when the descriptor setup itself
finds a closed peer (`EPIPE`, `ECONNRESET` or `ENOTCONN`, with the message "report sink fd setup
failed"; `RunFailure` at `docker/run_json.py:2202-2205`). The descriptor then holds records without a
verified trailer, and a caller treats it as absent. The engine writer loops a short write to completion,
retries `EINTR` and fails on a zero-byte write with `EIO`. On a nonblocking descriptor it waits with
`poll` on `EAGAIN`, and a closed peer shows as `POLLERR` or `POLLHUP` (`wait_writable` at
`src/report_sink_writer.cpp:456-463`); on a blocking descriptor the write itself fails with `EPIPE`, as
measured below (the write loop of `flush` at `src/report_sink_writer.cpp:483-506`). Sockets use `send`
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
| `PINEFORGE_COMMAND_SCRATCH_MAX_BYTES` | environment, positive decimal `uint64` | unset: no cap | Caps the bytes the command-store backings of one thread may extend, in total. A malformed value fails the run with `scratch_configuration_invalid`; exceeding it fails with `scratch_io_failed` |
| `PINEFORGE_COMMAND_SCRATCH_DIR`, `TMPDIR` | environment, a directory | `TMPDIR`, else `/tmp` | Without an arena the first scratch owner selects the run's directory. A command store uses `PINEFORGE_COMMAND_SCRATCH_DIR` if set. Later stores share the run file. `--spill-dir` sets the directory for engine scratch and unlinked report temporaries. A tmpfs or ramfs is refused. |
| `PF_SCRATCH_ARENA_FD`, `PF_SCRATCH_ARENA_BYTES` | environment | none | The inherited arena: descriptor 5 (only 5 is accepted) and its size in bytes, in whole 1 MiB chunks (under 1 MiB is refused). A run that crosses it fails with `report_sink_failed`, reason `arena_exhausted`, and the failure carries a lower bound of the bytes needed |
| `PF_SCRATCH_WINDOW_BYTES` | environment | 32 MiB | Total cap on the arena bytes mapped at one time, rounded down to whole pages. Mapped pages count toward the resident size while mapped |
| `pf_scratch_tables_v1` through `strategy_set_scratch_tables_v1` | descriptor of eleven maxima | disk tables; with `bounded_memory`, the policy values of [Scratch tables](@ref scratch_tables) | Sizes the fixed slab of the historical tables: `K_e`, `B_e`, `K_c`, `B_c`, `U`, `B_U`, `V`, `B_V`, `R` and the unused q pair. Exceeding a maximum fails the run with `scratch_capacity_exceeded` |
| `strategy_set_scratch_live_order_ids_limit_v1` | active IDs, `uint64_t` | 0 (no separate limit) | Optional maximum on live cohort IDs in bounded scratch. The jailed runner accepts `--limit-live-order-ids` (`docker/run_json.py:6027`). The limit does not resize the historical slab |
| `--limit-ta-lookback N` or `PINEFORGE_LIMIT_TA_LOOKBACK` | maximum bars back for series-length TA; captured at strategy creation (`pf_ta_lookback_limit_set_checked`, `include/pineforge/pineforge.h:2478`) | unlimited; `--tv-compat` selects 15,000 if neither is supplied | History grows with observations. A positive N allows a window of N + 1; a longer request fails with `pine_runtime_limit`. The flag overrides the environment, including when set to zero for unlimited history (`add_argument` at `docker/run_json.py:10312-10317`). This bounds the lookback, not process memory |
| A report sink (`strategy_set_report_sink_v1`, `strategy_set_report_sink_fd_v1`) | setter | none | Streams the trades and the equity curve to the sink instead of keeping them in the report. See [Report schema](@ref report_schema) |
| `--spill-dir DIR` | `docker/run_json.py` flag (`docker/run_json.py:5977`), available only when `run_json.py` is invoked directly: the release entrypoint forwards no command-line flags | the system temporary directory, then `/var/tmp` if disk backing is required | The writable directory for engine scratch and unlinked report temporaries when no arena is attached. The jailed profile refuses it |
| `--profile jailed` or `PINEFORGE_RUN_JSON_PROFILE=jailed` | `docker/run_json.py` flag (`docker/run_json.py:6155`) or environment (`environment_profile` at `docker/run_json.py:6028`); the release entrypoint forwards the environment form only | `unjailed` | Selects the bounded-memory table backend and the inherited arena for the Python host. It is the scratch profile of the engine run, not a read-only container: the entrypoint itself still compiles in `${TMPDIR:-/tmp}`. Every executed success report carries `diagnostics.run_profile` (`"jailed"` or `"unjailed"`) and `diagnostics.scratch_arena_jailed` (true only when the jailed profile ran and the arena admission succeeded; `_add_scratch_arena_diagnostics` at `docker/run_json.py:6620-6625`); the marker records the checked profile and the admission, not an independent check of operating-system confinement |
| `PINEFORGE_REPORT_SINK_FD` | environment, read by the release entrypoint (`PINEFORGE_REPORT_SINK_FD` at `docker/entrypoint.sh:904`) | unset | When set, the entrypoint passes `--report-sink-fd <value>` to `run_json.py`, so the report records stream to that inherited descriptor. `run_json.py` validates the value: a descriptor number from 3 through `INT_MAX`, not 5, not combined with `--report-sink`, not in a benchmark run (`PINEFORGE_BENCH`), not in a validate-only run and not the same number as `--run-phase-fd` (`_validate_sink_options` at `docker/run_json.py:6702`); a refusal is a `run_request_invalid` failure with exit status 2. Unset, nothing changes |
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
| Trade ledger (`TradeLedger`), descriptor window | 64 rows (`kResidentRows`) and a fixed payload tail of the same size | 200 B per row descriptor (`kRecordBytes`), so 12,800 B for the rows and 12,800 B for the tail; the four strings of a row are variable | Retiring sink runs erase published rows and return complete head chunks, keeping at most one head chunk per extent plus the unsealed suffix; each head retains fewer than 4,096 B of the newest retired index and payload bytes per file until the next zero-fill block completes or the chunk holding them is returned; other runs retain 200 B plus text per closed trade |
| Trade ledger, percentage averages | One set of sums and counts for each of three row prefixes: the sealed rows, the rows before the descriptor window, and all closed rows | Three fixed folds and one row ordinal in `sizeof(State)` | Reads use the complete fold without reading rows. Rewinds and changes to the percent or profit sign of older rows may replay descriptors from the sealed prefix to preserve the original order of addition. |
| Trade ledger, read cache | The [default byte budget](#memory_defaults) holds 195,066 entries on LP64: 761 full pages of 256 slots and a last page of 250. The first read creates the pointer table. Each page allocates on first touch. Through the cap each row has its own slot. Beyond it, the global row ordinal selects a four-way set, replacing its least recently used slot. Crossing the cap clears cached rows but keeps the pages. Retirement or rewind releases the pages. Copies start cold; moves transfer the cache. | 344 B per slot (`kLedgerEntryBytes`: 200 B record, 16 B key and generation, 128 inline string bytes). The default charges 67,102,704 B for entries plus 6,096 B for 762 pointers. An explicit 65,536-entry cap charges 22,546,432 B including 2,048 B for pointers. `cache_resident_bytes()` includes the fixed base, allocated directory and pages once, excluding allocator overhead, returned owning trades and separate materialized copies. | Writes publish to backing before a cache fill. A cold miss reads the requested descriptor and text. |
| Command journal | 2,048 events (`JournalStore::kMaxResident`, `src/native_order.cpp:2237`), in 32-event chunks (`kChunk`). Spilling stops when the incoming events fit or the resident count is at most 128 (`kKeepResident`, a stopping threshold rather than a floor) | Events own variable-size payloads. One journal prepared to spill also holds 163,880 B of transfer buffers: one 32,776 B write buffer and four 32,776 B reload buffers (`SpillStorage`, `src/native_order.cpp:2348`). The four decoded page slots hold the full values, including a large event's strings and opening lists | Each transfer holds up to 32,768 B of event data (`kSpillPageBytes`, `src/native_order.cpp:2242`) followed by an 8 B seal. A larger event gets one directory entry and spans as many transfers as needed. The final seal covers the directory record and all preceding page bytes. The journal verifies the whole page before decoding; for a spanning event it also checks each transfer again as it decodes |
| Order book | 4,096 rows | See the drain plateau below | Older rows |
| Command-store resident prefix / read cache | Up to five 64 KiB payloads, each with at most 128 direct-mapped lines in `ReadThroughCache`. Default K is `5 * (65536 + 128 * (ReadThroughCache::line_bytes(512) - 512) + 2048)` bytes (`CachedScratchBacking::kCommandScratchMemoryBytes`, `src/command_scratch_cache.hpp`): the slab includes all shared tags, pins and replacement metadata; the 2 KiB allowance bounds each decorator's fixed control. For another representable build default C = `kCacheBytes`, the same bound is `K = 5 * (C + floor(C/512) * (ReadThroughCache::line_bytes(512) - 512) + 2048)`. The bound still includes the former sequence index alongside trade, dependency, exit and dormant book storage. Pages larger than the selected payload (64 KiB by default) or smaller than 512 B bypass it | Independent of extent and bars. For internal payload capacity C and page size P, N = floor(C/P) and optional slab bytes are `C + N * (ReadThroughCache::line_bytes(P) - P)`; control bytes are separate. Capacities are `std::size_t` and page ids are 64-bit; no capacity-sized array enlarges the fixed object when the default is raised. Zero, sub-page or unrepresentable capacity bypasses. The host policy supplies independent inclusive allowances for the supported owners. Optional slab allocation failure selects direct backing I/O. The former 330 KiB K did not include the shared cache's larger metadata and no longer applies | Each disk store holds its prefix in the same slab until its extent exceeds the selected prefix capacity, then spills the prefix once and lends the slab to the shared read cache. Shared tags are constructed only after the entire prefix has landed. Failed spills retain the authoritative prefix for rollback and retry. Direct mode still charges logical extent against the same byte budget. Attached arenas retain direct mapped admission |
| Id-table read caches | The adapter no longer opens the four id tables. Their policy fields remain reserved. Standalone stores can still use `IdTableReadCache` with 4 KiB lines | The four reserved defaults total 192 KiB of payload. The adapter allocates none of it | Not applicable |
| Scratch files that request cache discards | 64 KiB of clean reads between discard requests (`ScratchFile::kCacheBytes`, `include/pineforge/detail/scratch_file.hpp:493`); writes use the configured batch size | On Linux the discard is advice to the operating system. It does not guarantee a limit on the pages in memory. The default map store does not request it | Not applicable |
| Report sink writer | a fixed 64 KiB buffer; a record line may not exceed 1 MiB | Counted in bytes | The sink file or stream |
| Position-tail read window | one fixed 64 KiB window | Counted in bytes | The position tail: a 30-byte footer plus the entry id per trade |
| Cohort roster (native working-request core, `cohorts_`) | One in-memory map node per cohort that holds a live origin: `WorkingRequestCore::cohort_add` inserts it and `cohort_remove` erases it with its last origin (`src/native_order.cpp`), and nothing checks the map's size. The roster follows live origins, including resting orders, and open lots. No engine constant caps open lots in the default profile: `pyramiding` is the script's own input, it limits same-side entries only when above 0 and does not cap `strategy.order`, and the native `max_open_lots` is optional and left unset by the Pine projection (`src/source/pine_adapter.cpp`). A bounded scratch host can cap live Pine cohort IDs; the cap does not limit origins within any one cohort | 96 B per open lot with one origin (estimate: the map node plus one `RequestHandle`, allocator headers not counted), which is 393,216 B (384 KiB) for 4,096 cohorts of one origin each; every further origin of a cohort adds one `RequestHandle` and vector growth. Measured on one run, trades equal to a build without the counter: 268 open lots at 10,000 bars and 269 at 100,000 bars (25,824 B; that plateau is most likely that script's own sizing, not a cap), and at most 2 on a script that adds and closes one lot per bar (10,000 and 35,000 adds), so it does not follow the bar count or the closed-trade count; the row is freed on close | Does not spill |
| Cohort-target index (native consumer) | Up to 4,096 rows: `kCohortOpeningIndexBytes` (64 KiB, a constant with no setter; production code uses the constant) divided by the row size, applied in `read_indexed_cohort_target` (`src/native_execution_consumer.cpp`). Reserved once, on the first indexed cohort read, even for a few lots; kept across commands and run begin; held until the native consumer is destroyed, so a reused engine run object keeps it. | 16 B per row, so 65,536 B (64 KiB) per native consumer (one per engine run object), independent of bars, trades and lots | Does not spill: above 4,096 open lots, and in the other fallback cases, the original reader answers instead |
| Report artifact I/O windows (`run_json`, unjailed route) | The per-run 6 MiB default budget reserves the final report's 1 MiB window first, then equity/trade spools and open/close/event columns. Each declared series adds a 64 KiB window after those six fixed files; the sink reader has a separate 64 KiB page. Sizes are defaults, not refusals. | At most 6 MiB + 64 KiB × S + 64 KiB for S declared series, independent of bars, trades and report size. Series are unlimited by default; `--limit-output-series N` applies before creation and bounds S by N | Disk-backed temporary files; the windows are the resident part |

For the short waiting-child parent-terminal fixture (short ids), the book and
journal caps give a per-engine definition plateau of 1,890,980 bytes (about
1.9 MB) on GCC 13.4 on x86-64. That figure moves with definition size and is not
a bound on total engine memory.

## Scratch bytes: the formula and a worked example {#memory_formula}

The scratch backing of a run is a sum of terms, one per store, each a count
multiplied by a bytes-per-entry figure:

```text
scratch bytes  =  base  +  sum over k of ( count_k x bytes_k )
```

`base` is the part that does not depend on the run's counts: the fixed
portion of the table slab (below) and the chunk and page rounding. The counts
are the run's own: `S` script bars, `T` closed trades, `D` distinct ids, `L`
the longest id in bytes, `Q` distinct id pairs (`D x D` at most), `R`
successor-root rows and `E` stored equity points. The per-store figures below
are logical peak bytes before the arena's 1 MiB chunk rounding. They are
derived by hand in [the arena bound](../design/arena-bound.md), which also
gives the rounding and the three command stores that this table leaves out.
That derivation is authored and not certified on the corpus.
The cohort, entry-rank, erased minima and consumed-cycle terms include
the former adapter tables and their indexes. Version 2.0.0 removed those
tables but kept the same allowances in the bound.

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
ledger window adds a fixed `12,800 + 12,800 = 25,600` bytes of heap, and the
spilled rows add `200 x 1,000 = 200,000` bytes of scratch plus their text.
These are hand-derived logical peaks, not an allocation or RSS measurement,
and they exclude the engine's own objects, the strategy's containers and the
input bars.

**The table slab.** The `bounded_memory` backend reserves space for the
former id tables in the slab prepared before the run. Its size, for a finite
batch of `S` input bars under the default manifest, is:

```text
slab bytes = 4096 x ( 14924 + ceil( 32 x S / 4096 ) )
```

The fixed `14924` pages (61,128,704 bytes) hold the erased, consumed, cohort and
exit-rank regions at their policy maxima, and `32 x S` bytes is the successor
root region. For `S = 100,000` the slab is `4096 x (14924 + 782) = 64,331,776`
bytes. The jailed profile charges this slab and the inherited arena together;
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
destination window when copying a stored report. `report_trade_resident_rows`
on an owned report returns the writer's peak row count, not process RSS.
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
machine pool has spilled. The four machine prefixes together cost at most
262,144 bytes with these defaults. Scratch space follows the records
written, including superseded ranges. The selection and settlement stages
also need fixed control storage and the ledger's fixed descriptor and
payload windows. Allow separately for current decoded strings, live
orders, lots, covers and exits, account and physical lots, and callers
that request a vector of results. These allowances do not bound those
objects or total process memory.

`pine::orders::Desk` shares one `CacheDefaults::DeskWindows::desk_owned_bytes`
accounting threshold (64 MiB by default) across live receipts and all outstanding
snapshots. These owners need stable storage in addition to the spillable
order prefix. Set `desk.set_desk_cache_policy({bytes})` before borrowing
or saving. `desk.owned_cache_usage()` reports `receipt_bytes`,
`snapshot_bytes`, their sum `resident_bytes()`, its high-water mark
`peak_bytes` and the threshold `limit`. `spill_pressure_bytes()` reports
the live bytes above the threshold, or all live bytes at zero. Crossing
the threshold never refuses a receipt, snapshot, copy or restore.

* The first `mutable_receipt<T>(ticket)` charges the ticket and value
  node, four words for tree links and colour, and `sizeof(T)` even if
  the value fits inline. For indirect allocations, pass their maximum
  combined bytes as a second argument on the first borrow and keep the
  payload within that reservation, including when copied. Borrowing again
  or requeuing keeps the original charge. Filling, replacing, refusing or
  retiring the ticket releases it.
* `snapshot()` charges the snapshot object, copied order, cover, lot and
  exit rows and their text including terminators. Its copied receipts
  count separately under `receipt_bytes`; the scratch ranges still use
  their original pools. Copies pay for their own payload, moves transfer
  it, and destruction releases it. Restoring adopts the saved budget and
  receipts and releases the snapshot charge. Caller edits to a returned
  `broker` after capture are caller storage; copying it charges its new
  contents. These are storage charges, not allocator or RSS measurements.

### Order link windows

Before beginning a run, call `defaults.apply_link(engine, windows)` with
`CacheDefaults::LinkWindows windows`. This installs the ordinary cache policy
and the link allowances. Each is in bytes. The run freezes its settings at
admission. Zero bypasses the resident prefix or selects the exact scan.
Tables share an allowance unless the row names separate owners.

| Field | Default | Contents |
| --- | --- | --- |
| `note_window_bytes` | 65,536 B | Half for note and text numbers, records and exact reverse indexes; the remainder for borrowed text and quantity wishes. A larger byte sequence moves to scratch. |
| `order_window_bytes` | 2,048 B per calculation | Accepted definitions, replacement indexes, cancellation queue, waiting children and delayed activations. Delivery reads one leg at a time. |
| `lot_window_bytes` | 65,536 B | Held tickets, entry order and the mutable step balances. A position-tail summary has its own window split equally between opening subtotals and live cohort handles. `opening_pages` controls historical ticket lookups. |
| `settlement_window_bytes` | 65,536 B | Account cuts, grouped child fills, opening states, permutation and slices. Whole and amended trades each use a ledger with its fixed transfer workspace and zero optional cache. |
| `input_window_bytes` | 65,536 B | Immutable input names, values and their lexical ordering, including sort workspace. |
| `fx_window_bytes` | 65,536 B | Staged rate timestamps and values, in supplied order. |
| `snapshot_window_bytes` | 65,536 B | Projected fixture positions, sibling links and the temporary exit lookup. Four integers per raw slot during construction. Larger books use the exact scan. Each synthetic queue has a separate window: a quarter each for row slots and encoded payload charges, half for the spill index. |
| `snapshot_payload_bytes` | 1,048,576 B | Maximum encoded size of a synthetic queue row including its unbatched versions. The first and last rows are writable fixture inputs. Two read slots allow a comparison without replacing its candidate. |
| `roster_window_bytes` | 65,536 B | Origin handles, the position table and its lists, working bracket tail, multiplicity index, iterator slot and parked gaps. Pass the same `windows` to both rosters to share the budget. Cohort fixtures split a separate window between opening handles and live units. |
| `intent_window_bytes` | 65,536 B | Ordered hash input for the last selected pre-roll evaluation. Longer statements spill to scratch. Encoding uses a 1 KiB buffer and replay uses 4 KiB. |
| `partition_cache_bytes` | 262,144 B | N-day plans, their directory and room for lazy generators. The least recently used plan leaves first. An oversized plan serves only its current call. |
| `exit_window_bytes` | 512 B | Exit payload visitor transfer size, from one byte at zero to the 512 B decoder buffer size. |
| `owner_window_bytes` | 65,536 B | Inline handles per frozen opening list. Larger lists keep one handle and use scratch. The version writer has a separate window for the encoded membership. |

Dereferencing a bracket iterator pins one working handle on demand.
`BracketRoster::pinned_bytes()` counts the handle once even if the iterator
is copied. Advancing, assigning or destroying the last reader releases the
value. The empty slot can be reused. Its full size is reserved from the
index allowance when it fits. With a busy or unavailable slot, or too few
bytes for one, the iterator reads the owned working tail directly.

After reserving the iterator slot, half the bracket window funds the count
index. Each generation of parked gaps can use up to a quarter of the
remainder after the slot, subject to available bytes. The gap records and
identity deltas split that space equally. `BracketRoster::visit_members`
walks the materialized handles in order. `visit_settled_gaps` supplies
position and count from a snapshot, even if the callback cancels a member.
The owning `members()` and `settled_gaps()` exports still build vectors.

For exit versions, `source::detail::visit_exit_payload` supplies borrowed
bytes at record offsets with text and element annotations. Owning reads
still materialize the complete record. For a frozen `BindOpenings` pass
both `openings` and `external_openings.get()` to `native_order::opening_count`
and `native_order::opening_at`. Rebuild callers that pass `LinkWindows`.

The `noexcept` whole-vector borrows `OriginRoster::members()` and
`BracketRoster::working_tail()` have no reader release operation.
`OriginRoster` also exposes native vector iterators and an allocation-free
`positions_of()` pointer per incarnation. These vectors and the reverse
table stay owning. `windows.roster_budget()` reports `current_bytes` and
`peak_bytes` including vector capacities, table nodes and buckets. Owning
storage can take the total above the window; `available_bytes()` then
returns zero. Erasing rows releases only storage actually freed. Another
lookup does not invalidate a borrow. Finish reading before mutating or
retiring roster entries.

The live-ID admission set holds at most the configured `live_order_ids_limit`
names. Zero disables the check and builds no set. A borrowed standing order's
strings and wish remain valid until the next book change. Spilled views use
file mappings; their virtual extent and the pages a reader faults in can
grow. Charge scratch backing, current decoded payloads, fixed transfer buffers,
caller-owned results, retained roster vectors and process RSS separately.

Migration: existing `StagedConfiguration` callers may still supply owning
values. The adapter captures a private snapshot; the overload accepting
`windows` selects its limits. `staged_cache_bytes()` reports the two allocated
prefixes (inputs, FX). To avoid an owning result use `visit_fixture_pending`
on the adapter or `visit_positions_of` on an origin roster. Return false
to stop. The vector exports remain available. Rebuild users of `BracketRoster`.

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
  `visit_waiting_children`, `visit_bound_close_handles` and
  `visit_group_recipients` deliver handles in the owning lists' order.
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
Kinds 6 through 10 keep their numbers and defaults. The adapter no longer
uses these five caches.

Every capacity is in bytes. `PF_CACHE_KIND_LEDGER_CACHE` (value 1) includes
decoded entries and the private page directory. It selects the largest row
count R satisfying
`R * TradeLedger::kLedgerEntryBytes + ceil(R / 256) * sizeof(void*) <= capacity_bytes`.
The entry width is 344 bytes and each page pointer is 8 bytes on LP64.
Both host and standalone byte settings use `TradeLedger::cache_rows_for_capacity`
(`include/pineforge/trade_ledger.hpp:83`). Explicit zero selects the engine's existing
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
| `ledger_cache_max_bytes` | 64 MiB | bytes | Provisional allowance for frequent closed-trade lookups, including page pointers. |
| `materialized_cache_bytes` | 64 KiB | bytes | Reuse borrowed rows and their strings; evict the oldest copy first. |
| `trade_pages` | L(512,128) | bytes | Keep 64 KiB of trade command pages hot. |
| `dependency_pages` | L(512,128) | bytes | Retain a separate 64 KiB of dependency keys and values. |
| `exit_pages` | L(P,⌊65536/P⌋) | bytes | Fit whole platform pages of source exit data; bypass on an unsupported page size. |
| `book_pages` | L(512,128) | bytes | Reuse 64 KiB of dormant-book index pages. |
| `retained_sequence_pages` | L(512,128) | bytes | Preserve retired kind 6 for old descriptors. |
| `cohort_id_pages` | L(4096,16) | bytes | Preserve retired kind 7. |
| `exit_rank_pages` | L(4096,16) | bytes | Preserve retired kind 8. |
| `erased_minima_pages` | L(4096,8) | bytes | Preserve retired kind 9. |
| `consumed_cycle_pages` | L(4096,8) | bytes | Preserve retired kind 10. |
| `position_tail_pages` | L(4096,16) | bytes | Read earlier position records and text in 4 KiB pages. |
| `successor_root_pages` | L(16,64) | bytes | Hold 64 committed successor records for root lookups. |
| `receipt_tail_pages` | L(32,64) | bytes | Hold 64 committed group receipts for scans. |
| `chain_segment_pages` | L(24,16) | bytes | Reuse 16 committed chain directory records. |
| `equity_curve_pages` | L(24,2730) | bytes | Keep complete equity points within 64 KiB of payload; sequential reads use a separate fixed block. |
| `ta_history_pages` | `default_history_bytes` | bytes | Keep short Series, numeric rings, HeldHistory and indicator windows resident and page long histories without reducing lookback. |
| `feed_calendar_pages` | 256 KiB | bytes | Reuse whole pages of each trade-day, week or month column. |
| `recorded_series_pages` | 256 KiB | bytes | Cache each recorded request tape unless its setter supplies a capacity. |
| `projection_exit_pages` | L(512,128) | bytes | Give the projection its own 64 KiB of exit data. |
| `order_cache_bytes` | `default_order_pool_bytes` | bytes | Share the projected book, group index, leg ranges, prices, labels and tickets. |
| `name_cache_bytes` | 64 KiB | bytes | Keep first appearances, name nodes and reverse lookups together. |
| `match_cache_bytes` | `default_match_pool_bytes` | bytes | Share candidate queues, ranks, membership, trails, cuts and prices. |
| `output_cache_bytes` | 64 KiB | bytes | Buffer fills, the outcome tail, deferred account cuts and each borrowed profit span. The separate `NativeQuerySnapshot` helper accepts one allowance for rows and text together. |
| `lot_cache_bytes` | 64 KiB | bytes | Bound the selection pool and staged trade ledger cache separately per settlement, with a separate allowance shared by cut indices, quantities and survivor rows. |
| `DeskWindows::desk_owned_bytes` | 64 MiB | bytes | Account for live receipts and outstanding desk snapshots together. |
| `TradeCachePolicy::fill_bar_pages` | 64 KiB | bytes | Hold 4,096 chart time cells before spilling. |
| `TradeCachePolicy::opening_pages` | 64 KiB | bytes | Hold 4,096 ticket cells before spilling. |
| `TradeCachePolicy::report_trade_pages` | 224 B per calculation | bytes | Batch complete numeric trade rows on the FULL route. |
| `NativeWindows::event_cache_bytes` | 64 MiB | bytes | Buffer drivers, accounts, callbacks and journal chunks independently. |
| `NativeWindows::match_cache_bytes` | 64 KiB | bytes | Bound each snapshot, cause, claim, crossing and observation sequence. |
| `NativeWindows::order_cache_bytes` | 64 KiB | bytes | Buffer births, activation grants, book indexes and transfers. |
| `NativeWindows::lot_cache_bytes` | 64 KiB | bytes | Keep recent open-lot fee marks available. |
| `NativeWindows::subscription_cache_bytes` | 64 KiB | bytes | Bound each series, feed name, bucket and range sequence. |
| `NativeWindows::calendar_cache_bytes` | 64 KiB | bytes | Share span certificates across four days; fall back to exact calendar lookup. |
| `NativeWindows::diagnostic_cache_bytes` | 64 KiB | bytes | Index warning objects without copying their text into the index. |
| `NativeWindows::feed_cache_bytes` | 64 KiB | bytes | Share the allowance per table of staged feed descriptors and pointer slots. Oversize arrays use scratch; the host still owns the bars. |
| `NativeWindows::event_payload_bytes` | 4,096 B | bytes | Journal payload visitor and optional codec preload per event. Text transfers use at most 4,096 B, one byte at zero, plus the existing page workspace. Zero disables preload. |
| `NativeWindows::tick_chunk_bytes` | 64 KiB | bytes | C trade tick conversion. Preflight covers the whole batch. The converted prefix goes to scratch before the first callback. |
| `NativeWindows::snapshot_window_bytes` | 64 KiB | bytes | Per index for C working and marked lot snapshots. Replacement temporarily keeps both indexes. Text is written to scratch and mapped for the lifetime of the snapshot. |
| `NativeWindows::output_chunk_bytes` | 64 KiB | bytes | Calculation plan points. A refused plan publishes no points. |
| `NativeWindows::site_window_bytes` | 64 KiB | bytes | Native feed labels across all site slices in a preparation. |
| `NativeWindows::request_window_bytes` | 64 KiB | bytes | Foreign subscription ordinals per host. |
| `NativeWindows::feed_window_bytes` | 64 KiB | bytes | Borrowed instrument slots, taken at first installation. The consumer still owns a contiguous table of the descriptors and pointers. |
| `NativeWindows::calendar_window_bytes` | 64 KiB | bytes | Pending calendar metadata, separately for opening and closing indices, taken at first insert. The installed calendar is an owning array. |
| `NativeWindows::delivery_window_bytes` | 64 KiB | bytes | Nested deliveries, at least the active frame. A scratch mapping holds older frames for nonthrowing pops. |
| `NativeWindows::caller_window_runs` | 1,024 | ordered runs | Caller identities, at least two for a split. Two runs for each request place and runtime instance, which can still grow, and 64 closed runs stay beside this window. A closed run is one record of 64 bytes in the scratch index, however many identities it holds. A merge writes 64 records at a time. Lookup reads the index through one buffer of 64 KiB. |
| `WindowCacheCapacity::pages` | ⌊`default_history_bytes` / L(8192,1)⌋ | pages | Give standalone numeric windows the same allowance as run-created ones. |
| `TailWindowConfig::successor_root_rows` | 64 | rows | Size standalone successor batches and their read cache. |
| `TailWindowConfig::receipt_rows` | 64 | rows | Size standalone receipt batches and their read cache. |
| `TailWindowConfig::chain_segment_rows` | 16 | rows | Size standalone chain index batches and their read cache. |
| `RuntimeHistoryOptions::runtimeHistoryResidentBytes` | 64 MiB | bytes | Keep short live replay inputs resident, then spool accepted bars. |
| `PF_SCRATCH_WINDOW_BYTES` | 32 MiB | bytes | Bound simultaneous arena mappings, independently of backing size. |
| `detail::o1::Shape::resident_pages` | 64 | pages | Fix the object store workspace at open; 4 KiB pages by default. |

Defaults given as a name or per calculation come from `cache_policy.hpp`. They
hold the working set of `default_order_calculations` calculations, with one
quarter on top. A longer run writes to scratch and gives the same results.

An engine run shares **one scratch cache** between its history stores. The
default is `default_spill_bytes`. Before the first spill its pages hold
the original bytes. When they fill, the engine writes them to one unlinked
file. Each store has its own logical offsets. The file reuses space released
by other stores. A read miss fetches a page or the remaining part of the
last page and replaces the least recently used page. Closing a run does
not invalidate a mapped report still owned by its caller. Temporary writes
need no durability sync. The final sync of the published report is separate.

Standalone windows can use the entire `default_history_bytes`. The in-memory
representation reserves 256 bytes per page for ownership metadata. The same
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
bar indices. Median, Mode, VWMA, ALMA, RCI, correlation and percentiles
divide it between their arrays in declaration order, with earlier arrays
taking any remainder. For correlation the first coordinate comes first;
for percentiles the call history comes before the ordered ranks. Pivots,
moving sums, simple-average EMA seeds, WMA, sample standard deviation,
variance, mean deviation, change, momentum, rate of change, rising, falling,
CCI, the flow rings, center of gravity, linear regression, percent rank and
positional lags use the same policy. Count each replay history separately
from the fixed window rebuilt when the requested length changes.
Growing a ring can select scratch early to fit the old and new data together.
Count each live checkpoint separately: a copy can share immutable backing
but has its own read allowance. Fixed owner state and a transfer buffer of
at most 8,192 bytes per operation are separate from optional cache lines.

`ta::PercentileWindow::push_paged` and `repush_paged` return a borrowed
view, empty during warmup. Read it by index or call `nearest_rank` or
`linear_interpolation` before the next update. These reads need no full
vector. The existing `push` and `repush` return null during warmup and
then a pointer to the complete vector. For ranks that fit, this is the
resident array. For larger ranks the requested export costs one extra
double per rank until a paged update or destruction. Checkpoints do not
copy this export.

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
of width `w`, the tail holds `floor((bytes - read_line_bytes) / w)` complete records. When
that is zero, a writer still needs one transfer record. File extents and
the logical number of records can grow independently of the windows.

Standalone native row sequences reserve 4 KiB of allowances of 8 KiB or more
for reading consecutive spilled records. Runs use the shared cache instead.
The journal takes whole chunks of 32
events, at least one and at most 64 chunks, plus a partial edge and one
spare. Event payloads are separate. Candidate reuse charges two slots per
candidate for vector growth and resumes full scans when the cache fills.
Allow separately for one borrowed fee mark, one active series while reading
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
child before advancing if it must outlive the iterator. The owning
`runtime_subdivide` result still costs one bar per child. Instrument feeds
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
| Trade ledger | 64 descriptors and a payload tail, plus the default decoded cache with or without a report sink | 25,600 B for descriptors and tail in the fixed base, plus up to 67,108,800 B for allocated pages and directory on LP64; see [fixed resident bounds](#memory_fixed) |
| Command journal | Up to 2,048 resident events at the default; large publications cross the same spill boundary as individual commands | Not a constant per event; plus 163,880 B of transfer buffers per journal once it prepares to spill |

## Report, journal and ID windows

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
| Admission journal | `admission_cache_bytes`, 64 KiB for event payloads and separately for outstanding IDs. Crossing either migrates to the command store. `Journal(bytes)` starts directly on scratch with that backing cache. `journal_window_bytes` is a 512-byte reader page; a text callback gets at most 256 bytes at a time. |
| Admission command and review frames | `capture_payload_bytes`, 64 MiB. Pass the trailing byte argument to the capture constructor to override. Nested rows, external name capacities and review resolutions count. Excess stays pinned through completion. |
| Projected lots and retained plays | `order_cache_bytes`, 64 KiB by default. Pass the allowance to `ProjectedBook` or `PositionProjection::set_order_cache_bytes`. The former spills and borrows play IDs; the latter keeps `plays()` contiguous and charges excess capacity through restore. |
| ID pairs and resident IDs | `id_window_bytes`, 64 KiB for the explicit reference map before spill. `resident_id_bytes`, 64 MiB per resident table, set with `set_resident_id_bytes`. The charge covers row, name, index nodes and a reserved held slot. Eligible rows spill first; excess is charged while resident. The existing host-selected live ID limit is separate. |
| Hash ordering | `hash_cache_bytes`, 64 KiB of optional address slots, shared equally by outer and inner sorts. Larger sorts use the existing fixed scratch sequence merge workspace (four 64 KiB windows per active sort, plus controls). |
| Process registries | `endpoint_slots`, 4096 distinct concurrent quota sockets; `replay_handle_limit`, 4096 simultaneous replay configurations. Excess registrations are charged until removal. A duplicate socket shares a slot; a copied replay shares its immutable configuration but has its own cursor. |
| Allocation observer | `accounting_window_bytes`, 64 KiB per walk or the argument to `OwnedStorage(bytes)`. Address and type identities spill together. The window then covers the read cache. `observer_workspace_bytes` includes the spill control object separately from the measured owner's allocations. |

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
For large diagnostics use `Journal::visit_events`, `visit_journal_record`,
`visit_draft`, `visit_failure_json` or `visit_escaped_string`. Consume each
fragment during the callback. The JSON readers take a byte allowance,
clamped to 1–4096 bytes per transfer. An empty text field has one empty
fragment. `IdPairStore::visit_parts` uses 1–512 bytes per transfer.
Owning projections (`events()`, field vectors, decoded events, escaped
strings and legacy live patches) still require space for their requested
contents. `LiveReportAccumulator::visit_update` sends trades, security
rows and names in order; publish those suffixes only if the call succeeds.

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

The 64 MiB allowance and the 100,000 counts are provisional; the final default is set from the speed box.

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

The legacy drawing arena keeps up to the declared count plus six records
(ten for linefills) before spilling, or spills sooner under byte pressure.
The cap sizes the resident window only. A scratch index preserves issued
IDs, including deleted records, and a checkpoint shares its immutable
history. `spilled_records()` reports the logical records on that path.
Explicit slot arenas still reclaim deleted slots and can page their label
text separately. Prefer builtin getters when you only need a field.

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
not reject a shape or change the solver. In a power, successive products
reuse workspace. The eigenvalue export has its own optional window.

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
  (a host that makes one attempt, such as the current development service,
  returns the failure instead).
* An engine export or report field that returns a planned byte count before a
  run: none exists in this release, so the formula and the constants above are the
  only way to size a run before it starts.

## What scales with what {#memory_scaling}

`N` is the number of script bars, `T` the number of closed trades and `R` the
number of live and pending orders. The last column is the version that fixes
or bounds the row.

The row allowance cannot evict live orders and open lots. On 64-bit
libstdc++ with 32-byte strings, the structure sizes, **text apart**, are
240 B per waiting `Order`, 128 B per order-machine `Lot`, 72 B per
`Account::Lot` and 168 B per `PyramidEntry`. An open lot represented in
all three books therefore uses 368 B. Add 248 B per standing `Cover`
and 400 B per lot `Exit` where applicable. These sizes exclude separate
allocations for text, vector spare capacity, indexes and the contents of
the scratch-backed slices. A partial fill can leave a smaller live lot;
the last cut removes it. Vector capacity can survive that removal.

| What | Grows with | Where it lives | Fix |
| --- | --- | --- | --- |
| C/C++ or Python host with no sink: equity curve | `N`: 24 B per script bar and another 24 B per point for the FULL report. Serialized report text is separate. | Heap by default. A row allowance puts older batches on scratch and oversized report arrays in writable mappings. | Account for disk scratch or jailed arena memory as in [Report memory](#memory_sink). A sink avoids the owning array. |
| Same route (no sink): closed trades | `T`: one ledger record plus text per trade | Scratch with a fixed descriptor window and a byte-limited decoded cache. A FULL report above the [numeric row limit](#memory_trade_windows) uses a writable mapping. The array's virtual size and backing extent grow with `T`. | Install a report sink to avoid the closed-row array |
| Default report sink route (native or Pine host, history streamed or not) | Equity-report buffers are bounded (an editable tail and one 64 KiB writer batch, plus bounded metric-read windows); the ledger has 64 descriptor rows and a [byte-limited read cache](#memory_defaults). Closed-trade rows below the published base are released only with an explicit no-history capability and a streamable policy (a read below the base then refuses with `engine_invariant`); retirement also releases the ledger's cache pages, which the retained rows allocate again by first touch; otherwise the full history is kept (`O(T)`). The trailing block of rows that share the last exit time stays resident only when history is streamed (`K` lots closed at one time, `O(K)`). Binary curve scratch grows at 24 B per script bar; `E` output and the default path route's JSON artifact also grow | Disk scratch without an arena; RAM-backed scratch in the jailed arena, plus resident buffers and the sink file or stream; sources in [Report memory](#memory_sink) | Not applicable |
| Pine product host (`PineStrategyHost`) | It cannot select `STREAMED` or `SUMMARY_ONLY`. With a sink installed and the default report mode (the legacy route) its resident equity buffers and ledger cache are bounded as in the row above: the curve through the scratch writer (`ScratchCurveWriter` at `src/engine_report.cpp:1889`), selected by the Pine host's report policy (`KernelRecordedAtHostMarks` at `src/source/pine_adapter.cpp:1049`) and the install condition (`report_policy` at `src/engine_report.cpp:1883`); and the ledger through its fixed descriptor window and lazy read cache. Script containers are accounted for separately | Resident equity buffers and ledger cache bounded; curve scratch grows on disk or in the jailed RAM-backed arena; see the containers below | Not applicable |
| Pending-book reads | `R`: `O(R^2)` for a size or a late indexed copy, `O(P R^2)` for a full indexed walk of `P` projected rows, up to `O(R^3)` when `P = R`; this is time, and it was already so in v1.6.3 | CPU | Planned, with no release date |
| Adapter cohort lookups | The former cohort table searched resident rows and a scratch index | CPU and scratch reads | Version 2.0.0 removed that table |
| Waiting orders and open lots | `R` working orders plus the open lots and their reservations; structure sizes above | Live vectors on the heap | Limit concurrent orders and open lots separately from retained history |
| Closed-trade reads from a script | `O(T)` per call, one scratch read per older row; not measured | CPU and scratch I/O | Planned, with no release date |
| The strategy's own containers (arrays, strings, maps, matrices, user-defined types, series and indicator history, drawing objects) | What the script stores | Heap and, for paged containers, the script store. A Pine map stores entries, key index and string payloads in the store. Maps and generic matrices share the run's element store for opted-in values; opaque values without a codec use charged owning slots. | Maps have used paged storage since 1.8.0. Ordinary map reads and writes now leave frequently used disk pages available in the operating system's cache |
| Distinct ids, pairs and successor rows | `D`, `Q`, `R`, by the formulas above | Scratch, or the slab | Bounded by the admitted maxima |
| Input bars | `N` bars of OHLCV | The host | Not applicable |

## When a bound is exceeded {#memory_failures}

| Signal | Meaning |
| --- | --- |
| `scratch_capacity_exceeded`, argument `resource` | `cohort_ids_total`: historical cohort IDs or their aggregate bytes exceed `U/B_U` (default 65,536 IDs / 4,194,304 bytes); `cohort_orders_live`: admission would exceed the host's explicit live-ID limit in the bounded profile; `cohort`: an ID is longer than 64 bytes, generic cohort-region capacity, or a nonzero generic Store live-object policy. Other names identify the exhausted slab region, except `layout`, which labels a layout refusal and is not a byte region. Refusals precede store changes. The former capped Store default is now 0 (unbounded); exact native limits replace normalization, and finite text omits the approved maximum. Native embedders/tests alone set this policy; scripts need recompilation with new headers for the default. Admit larger maxima, close/cancel live orders sooner, or use shorter/reused IDs as applicable before another attempt |
| `report_sink_failed`, reason `arena_exhausted` | The inherited arena filled. A host may re-place the run on a larger arena; one that makes a single attempt returns the failure |
| `scratch_io_failed` | A scratch read, write, create or resize failed, including real syscall `ENOMEM`, or the command-scratch byte cap was reached |
| `report_sink_failed`, reason `scratch_io` | The native command journal could not read or write its scratch file, or the page did not match its directory record and seal. File-offset exhaustion, disk errors and missing bytes remain typed failures. A failed spill leaves the event resident for retry |
| `scratch_configuration_invalid` | `PINEFORGE_COMMAND_SCRATCH_MAX_BYTES` is not a positive decimal |
| `out_of_memory` | A required C++ allocation failed, including script scratch, arena directories/metadata, store workspace, owning decode, caller-owned output values or error-diagnostic construction. It is not relabelled as I/O or a capacity failure |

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
