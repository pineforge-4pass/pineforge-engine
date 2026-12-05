# Memory management {#memory_management}

@tableofcontents

This page tells a host how much memory a run can use, which part of it is
bounded, and which part grows with the bars, the trades or the open orders of
the strategy it runs. Figures are engine constants, documented admission
policy values, or formulas evaluated by hand from the sources named. None is
an RSS measurement unless the text says it was measured. A figure that was not measured says so in its
row.

## Where a run's memory lives {#memory_places}

| Place | What is in it | Grows with |
| --- | --- | --- |
| Process heap | The engine's working book window, the resident windows of the stores below, retained placement rows, settled bracket-family records, the resident parts of the strategy's containers (including map handles and their read caches), the equity curve when no report sink is installed, and the owning arrays of a FULL report | See [what scales with what](#memory_scaling) |
| Scratch backing | The spilled part of the trade ledger, the command journals, the order book, the id tables, the report chain and the default script store for Pine maps. Without an arena these are unlinked files in a writable, disk-backed directory (`TMPDIR`, else `/tmp`; a tmpfs is refused). In the jailed profile they live in the inherited arena (descriptor 5, a sealed memfd), which the host charges as memory | The run's own counts (including bars, closed trades, distinct ids, successor rows and map entries) |
| Input bars | The OHLCV arrays. The engine borrows them and copies nothing; they must outlive the run. `docker/run_json.py` maps a binary bars file privately, copy-on-write, so touched pages count toward its resident size | Input bars N |

The jailed/no-sink stdout route, J0, keeps the legacy result behavior: a FULL
result may retain `O(T)` closed-trade rows and its FULL report projection is `O(T)` heap. With a report sink and a script that never reads closed-trade history by index, closed trades below the published base are not retained in the arena or scratch file beyond the newest retired index and payload bytes per file, fewer than 4,096 bytes (about 24 trade descriptors); disk scratch is anonymous, unlinked and never reopened, while hosted arena bytes stay in the run-owned chunk until the run ends, and the bytes are released when the ledger is cleared or destroyed;
otherwise full history is kept (O(T)). Retirement requires the optional compiled-module symbol `strategy_reads_trade_history()` to return zero and the existing streamable policy; a missing or nonzero symbol keeps full history. A below-base read on a retiring run refuses with `engine_invariant`.

After the last result read, call `BacktestEngine::release_run_results()` in C++
or `strategy_release_run_results_v1()` in C to close the run's ledger, report,
and native journal scratch while keeping the handle. The closed trade count
stays available. Trade row, report, and journal reads refuse until the next
begin. Read or finalize the report first if you need the sink's output.

## Report memory: resident buffers, disk and the jailed arena {#memory_sink}

Default C/C++ and Python callers without a report sink keep the native equity
curve on the heap: **24 B per script bar plus vector spare capacity**
(`pf_equity_point_t` include/pineforge/pineforge.h:329-333;
`equity_curve_` include/pineforge/engine.hpp:853).
Building the default FULL report then adds an owning **24 B per script bar**
copy (`equity_curve` src/engine_report.cpp:792-795).

On the default sink route, the engine releases the resident vector and installs
a scratch writer (`equity_curve_` src/engine_report.cpp:1569-1579), keeping an editable
tail for reporting (`fill_report_sink_metrics_section`
src/engine_report.cpp:1830-1844).
The writer batches **2,730 points of 24 B**, within a **64 KiB** window
(`kScratchWindowPoints` src/report_scratch.hpp:20-22;
`ScratchCurveWriter::State` src/report_scratch.cpp:160-168).
Metrics re-read scratch through 24-byte point-cache lines plus one fixed 65,520-byte block workspace, included in `cache_control_bytes()`
(`compute_report_sink_metrics` src/engine_report.cpp:1807-1828;
`ScratchCurveWindow::State` src/report_scratch.cpp:278-334); backing misses adjacent to the previous lookup fill aligned blocks of up to 2,730 points; other backing misses and bypasses read one point.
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
(`write_trailer` at `src/report_sink_writer.cpp:652`).

The default **unjailed** `run_json` route, with a sink-capable module,
installs a temporary path sink (`_new_report_sink`
docker/run_json.py:6328; `_ReportSink` docker/run_json.py:6952).
The full equity curve is **not resident**: with disk scratch and no arena
attached, its resident equity-curve buffers are **O(1) in bars**.
Binary curve scratch on **disk** still costs **24 B per script bar**
(`flush` src/report_scratch.cpp:235-242):
**6 MiB at 262,144 bars** and **48 MiB at 2,097,152 bars**, calculated payload
sizes excluding other scratch and output.
The sink's `E` output and the default route's JSON artifact also grow with
the bar count: `_build_sink_report` docker/run_json.py:8356 supplies lazy
record arrays, and `_prepare_stream_report` docker/run_json.py:8213
serializes them to a temporary artifact. The final artifact's aligned I/O
window is fixed at **1 MiB** (`report_window` docker/run_json.py:7827;
`_json_temporary` docker/run_json.py:8217-8218).
Columns and spools select **1 MiB** or **64 KiB** windows from the per-run
budget below; the sink reader keeps its **64 KiB** window
(`_BoundedJSONFile.window` docker/run_json.py:7533;
`_UncachedSinkFile` docker/run_json.py:7742-7744;
`_JSONColumn` docker/run_json.py:7854).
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
src/engine_report.cpp:1427), and `ScratchFile::open`
include/pineforge/detail/scratch_file.hpp:370-378 selects it.
Linux jailed admission requires sealed memfd backing
(`strategy_require_report_scratch_arena_v1` src/c_abi.cpp:1605).
The hosting wrapper supplies `PF_SCRATCH_ARENA_BYTES`
src/scratch_arena.cpp:400-401.
The engine never resizes that backing (the sizing comment above `ScratchArena`
include/pineforge/detail/scratch_arena.hpp:82-121).
Arena allocation rounds to **1 MiB chunks**
(`kChunkBytes` include/pineforge/detail/scratch_arena.hpp:123;
`grow` src/scratch_arena.cpp:312-324); metadata and other stores are additional.
Bounded mapping windows do not remove that arena memory cost.
Exhaustion fails closed with typed `report_sink_failed`
(`ReportScratchIoError` include/pineforge/detail/scratch_arena.hpp:16-21),
reason `arena_exhausted` src/scratch_arena.cpp:249-253.
There is no RAM fallback (the comment on `ScratchFile`
include/pineforge/detail/scratch_file.hpp:173-179).

A **jailed run without `--report-sink-fd` has no sink at all**:
`_new_report_sink` docker/run_json.py:6328-6349 returns `None`, so it retains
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
(`SpooledReportArray` runner/report_spool.hpp:290), and a `--report-jsonl` line
is written to stdout from those files (`write_cumulative_line`
runner/main.cpp:1005) instead of being rebuilt from a retained document. With
`--native-event-retention window` only, the
curve for the exact ratios is the engine's binary curve scratch file, read
through one 64 KiB window, and the points the reader has taken leave the
engine's own vector as well (`LiveReportAccumulator` src/live_report.hpp:30);
a default run keeps that curve in memory, as 1.13.0 did, and creates no curve
scratch file.
`--native-event-retention window` keeps only the unread window of the
kernel's event record (`keep_live_event_window` src/live_report.hpp:59);
without the option the runner does not call it and the configuration's whole
record stands. The run spec and every hash are the same either way;
`commands` keeps the whole command journal and every account row, and `full`
keeps every event, both growing with the inputs processed. Under the window a
polling host loses no command it acknowledges, and keeps no driver point or
account row; every event let go unread is counted per kind by
`native_events_dropped` (C: `strategy_native_events_dropped_v1`).
A report checkpoint above 512 inputs, and every checkpoint of a run with
`--native-event-retention window`, is folded through the same spooled arrays
(`fold_full_report` runner/store.cpp:364), reading every report row from
cursor 0 where 1.13.0 started from the nearest earlier checkpoint; at the
boundaries K, 2K, 4K, ... the checkpoints up to 2^m·K read (2^(m+1) − 1)·K
rows in all, less than twice the last boundary's cursor. With `--native-event-retention
window` (`LedgerOptions::stream_large_checkpoints`), a payload above the 1 MiB
JSON frame is written into its row in pieces, at any cursor
(`write_report_checkpoint` runner/store.cpp:480) and stored as a BLOB with the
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
script bar (`broker_state_hashes_` include/pineforge/engine.hpp:862, appended
at `broker_state_hashes_` src/native_execution_consumer.cpp:10048 and not
released on this route); the selected,
sink and whole-array routes, which first put the curve back in the engine; a
ledger on a memory filesystem, where under `window` the curve scratch is refused and the
runner keeps the curve in memory with a printed warning, and the spooled rows
sit in that filesystem's memory with a printed warning (in every mode);
`--native-event-retention`
`commands` or `full`, which keep events that grow with the run; the `report`
export command, which folds the report as a tree; and the strategy's own
stores that the rest of this page lists.

`test_native_live_report_memory` checks it (`report_memory`
tests/test_native_live_report_cli.cpp:1252). The row drives the real runner's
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
payload (`_map_bar_file` docker/run_json.py:2821), and the touched pages
count toward resident size as the run reads them. A read of the source sites
in `load_bars_bin` (docker/run_json.py:2915) finds no further per-bar copy of the chart, but
this page publishes no measured figure for the route and does not give the
reading as a bound; the sink and arena paragraphs above govern the report
bytes.

The sink-off jailed route buffers the whole report text before writing to
stdout, so a serialization error publishes no partial report
(`_prepare_report_json`, `docker/run_json.py:8238`; publication in
`_write_report`, `docker/run_json.py:5082`). Its UTF-8 byte buffer uses about
one byte of resident text per output byte, plus bounded encoding and
read-back buffers, on top of the input mapping and the engine's storage:
this is `O(output)` memory for the report the caller requested. Passing
`--report-sink-fd` selects the fd sink before the jailed no-sink fallback
(`_new_report_sink`, `docker/run_json.py:6328`), avoiding the full report-text
buffer; stdout then buffers only the bounded summary.

## The report-sink descriptor: what a caller passes and what it gets {#memory_sink_fd}

This section is for a host that starts the release container (or `docker/run_json.py`) and reads the
report from an inherited descriptor instead of a file. It states what the engine tree guarantees. A
statement the tree does not settle says so.

**Which image has it.** The environment variable `PINEFORGE_REPORT_SINK_FD` is read by the release
entrypoint only from engine 1.8.0 on (`docker/entrypoint.sh:892`).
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
`run_json.py --capabilities-json` (`_capabilities_main` at `docker/run_json.py:5159`) carries no
report-sink key, so it is not a probe.

The historical grep counts above do not identify newer builds: the build manifest also
mentions the variable (`docker/entrypoint.sh:245`). On those builds, check that the
entrypoint actually passes `--report-sink-fd` (`docker/entrypoint.sh:892`), or compare
the installed file with the release checksum.

**What the caller passes.** A descriptor number N, open for writing in the process that executes the
entrypoint: a FIFO or an `AF_UNIX` stream socket. N is from 3 through `INT_MAX` and is not 5. A request
that breaks any rule below fails at argument validation, before any bar is read, as one failure line on
stdout with code `run_request_invalid` and exit status 2 (`_validate_sink_options` at
`docker/run_json.py:6282`):

| Refused | Why |
| --- | --- |
| N below 3 or above `INT_MAX` | outside the range |
| a value that is not an integer, an empty string included | the option is an integer option (`--report-sink-fd` at `docker/run_json.py:5633`), so the argument parser refuses it with the same code and exit status |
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
descriptor uses it (`_new_report_sink` at `docker/run_json.py:6328-6349`). A strategy library without the five descriptor-sink
symbols fails with the typed `symbol_missing` reason (same lines).

**What is written to the descriptor.** The `pf-report-sink/v1` stream described in [Report
schema](@ref report_schema): newline-delimited JSON, each line at most 1 MiB (`MAX_LINE_BYTES`,
`docker/pf_sink.py:30`), one header line, then equity (`E`) and trade (`T`) records, and when requested
the `O`, `V`, `K`, `X` and `H` records, then one trailer line
`{"trailer":"pf-report-sink","version":1,"counts":{...},"sha256":"..."}`. The sha256 covers the header
and every data line with its LF, not the trailer. The writer and the header are byte-identical in v1.7.0
and at main. `run_json.py` closes the descriptor after the run through the `close` method of `_InheritedSinkFd`
(`docker/run_json.py:6371-6385`), so a reader sees EOF.

**What stdout carries.** Only the bounded summary document: about 9 KB in the measured runs (9,274 bytes
at 2 M bars), with no trade or equity array. Do not use it to verify the stream: the stdout summary of a
measured jailed descriptor run carried no sha256 of the stream, so a caller has nothing there to compare
the trailer against.

The process entry reserves the caller's original stdout as a private report descriptor before argument parsing or
strategy loading (`_ReportOutput` at `docker/run_json.py:8702`; `_host_main` at
`docker/run_json.py:8907`). It redirects native fd 1 to fd 2, and writes the summary and every typed
failure through the saved descriptor. The native stream N stays on the descriptor supplied by the caller.
Isolation holds only when the harness keeps stdout and stderr separate. If they name the same file
(for example, with `2>&1`), the host writes one stderr line,
`report channel not isolated: stdout and stderr are the same file`, and continues the run and report
publication through the saved descriptor.
The host refuses a report descriptor that shares a number or open file with N, the phase descriptor, or
arena fd 5, using `run_request_invalid` (`_validate_report_fd_separation` at
`docker/run_json.py:8869`). The library can write the saved descriptor because it runs in this process.
The descriptor is non-inheritable, so exec'd children do not get it. Code that deliberately writes
through that file description can still affect the report. This transport arrangement isolates
ordinary native fd 1 output when the streams stay separate; it is not a security boundary.

Imported library calls write reports and failures to the current Python stdout without reserving or
redirecting descriptors (`_report_output` at `docker/run_json.py:8824`). Each call to the library entry
gets its own publication guard, so repeated runs remain independent (`_LibraryReportRun` at
`docker/run_json.py:8681`).

**When the report is complete.** The verified trailer is the completion marker, and EOF alone is not.
Read every record as provisional until the trailer's counts and sha256 equal what the reader counted and
hashed. The reader `SinkReader` in
`docker/pf_sink.py` does this check: its `_finish` rejects a count or sha256 mismatch and bytes
after the trailer (`SinkReader._finish` at `docker/pf_sink.py:381-399`), and a stream that ends without a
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
with `reason` `sink_exhausted` (`sink_exhausted` at `docker/run_failure_codes.json:1197`). A sink failure carries code `report_sink_failed` and a `reason`
from the closed list of the catalog (`report_sink_failed` at `docker/run_failure_codes.json:1165`):
`arena_exhausted`, `arena_io`, `arena_backing`, `scratch_io`, `sink_io`, `sink_peer_closed` and
`sink_exhausted`. Only some reasons carry sizes: `arena_exhausted` carries `high_water_bytes`,
`arena_bytes`, `claimed_bytes`, `store` and `needed_bytes_lower_bound`, `sink_exhausted` carries
`sink_bytes` and `cap_bytes`, and every other reason carries `reason` alone, a closed reader included.
A write error while `run_json.py` prepares the report in scratch is raised as `RunFailure` with
`scratch_io` (`docker/run_json.py:8229-8230`); it is not a write to the descriptor. `sink_peer_closed` is also raised when the descriptor setup itself
finds a closed peer (`EPIPE`, `ECONNRESET` or `ENOTCONN`, with the message "report sink fd setup
failed"; `RunFailure` at `docker/run_json.py:6411-6414`). The descriptor then holds records without a
verified trailer, and a caller treats it as absent. The engine writer loops a short write to completion,
retries `EINTR` and fails on a zero-byte write with `EIO`. On a nonblocking descriptor it waits with
`poll` on `EAGAIN`, and a closed peer shows as `POLLERR` or `POLLHUP` (`wait_writable` at
`src/report_sink_writer.cpp:380-387`); on a blocking descriptor the write itself fails with `EPIPE`, as
measured below (the write loop of `flush` at `src/report_sink_writer.cpp:407-431`). Sockets use `send`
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
| `PINEFORGE_COMMAND_SCRATCH_DIR`, `TMPDIR` | environment, a directory | `TMPDIR`, else `/tmp` | Where scratch files go when no arena is attached: `TMPDIR` for the trade ledger, the report files and the command stores; `PINEFORGE_COMMAND_SCRATCH_DIR` for the command stores only (when `run_json.py` is invoked directly, `--spill-dir` also sets the directory for engine scratch and unlinked report temporaries, below). An explicit directory never falls back; a tmpfs or ramfs is refused |
| `PF_SCRATCH_ARENA_FD`, `PF_SCRATCH_ARENA_BYTES` | environment | none | The inherited arena: descriptor 5 (only 5 is accepted) and its size in bytes, in whole 1 MiB chunks (under 1 MiB is refused). A run that crosses it fails with `report_sink_failed`, reason `arena_exhausted`, and the failure carries a lower bound of the bytes needed |
| `PF_SCRATCH_WINDOW_BYTES` | environment | 32 MiB | Total cap on the arena bytes mapped at one time, rounded down to whole pages. Mapped pages count toward the resident size while mapped |
| `pf_scratch_tables_v1` through `strategy_set_scratch_tables_v1` | descriptor of eleven maxima | disk tables; with `bounded_memory`, the policy values of [Scratch tables](@ref scratch_tables) | Sizes the fixed slab of the historical tables: `K_e`, `B_e`, `K_c`, `B_c`, `U`, `B_U`, `V`, `B_V`, `R` and the unused q pair. Exceeding a maximum fails the run with `scratch_capacity_exceeded` |
| `strategy_set_scratch_live_order_ids_limit_v1` | active IDs, `uint64_t` | 0 (no separate limit) | Optional maximum on live cohort IDs in bounded scratch. The jailed runner accepts `--limit-live-order-ids` (`docker/run_json.py:5694`). The limit does not resize the historical slab |
| `--limit-ta-lookback N` or `PINEFORGE_LIMIT_TA_LOOKBACK` | maximum bars back for series-length TA; captured at strategy creation (`pf_ta_lookback_limit_set_checked`, `include/pineforge/pineforge.h:2357`) | unlimited; `--tv-compat` selects 15,000 if neither is supplied | History grows with observations. A positive N allows a window of N + 1; a longer request fails with `pine_runtime_limit`. The flag overrides the environment, including when set to zero for unlimited history (`docker/run_json.py:9718`). This bounds the lookback, not process memory |
| A report sink (`strategy_set_report_sink_v1`, `strategy_set_report_sink_fd_v1`) | setter | none | Streams the trades and the equity curve to the sink instead of keeping them in the report. See [Report schema](@ref report_schema) |
| `--spill-dir DIR` | `docker/run_json.py` flag (`docker/run_json.py:5644`), available only when `run_json.py` is invoked directly: the release entrypoint forwards no command-line flags | the system temporary directory, then `/var/tmp` if disk backing is required | The writable directory for engine scratch and unlinked report temporaries when no arena is attached. The jailed profile refuses it |
| `--profile jailed` or `PINEFORGE_RUN_JSON_PROFILE=jailed` | `docker/run_json.py` flag (`docker/run_json.py:5682`) or environment (`environment_profile` at `docker/run_json.py:5630`); the release entrypoint forwards the environment form only | `unjailed` | Selects the bounded-memory table backend and the inherited arena for the Python host. It is the scratch profile of the engine run, not a read-only container: the entrypoint itself still compiles in `${TMPDIR:-/tmp}`. Every executed success report carries `diagnostics.run_profile` (`"jailed"` or `"unjailed"`) and `diagnostics.scratch_arena_jailed` (true only when the jailed profile ran and the arena admission succeeded; `_add_scratch_arena_diagnostics` at `docker/run_json.py:6208-6213`); the marker records the checked profile and the admission, not an independent check of operating-system confinement |
| `PINEFORGE_REPORT_SINK_FD` | environment, read by the release entrypoint (`PINEFORGE_REPORT_SINK_FD` at `docker/entrypoint.sh:892`) | unset | When set, the entrypoint passes `--report-sink-fd <value>` to `run_json.py`, so the report records stream to that inherited descriptor. `run_json.py` validates the value: a descriptor number from 3 through `INT_MAX`, not 5, not combined with `--report-sink`, not in a benchmark run (`PINEFORGE_BENCH`), not in a validate-only run and not the same number as `--run-phase-fd` (`_validate_sink_options` at `docker/run_json.py:6282`); a refusal is a `run_request_invalid` failure with exit status 2. Unset, nothing changes |
| `pf_cache_policy_v1` through `strategy_set_cache_policy_v1` | optional bytes per supported cache kind, per handle | internal defaults (next section) | Chooses optional resident cache sizes. Omitted kinds use defaults; explicit zero bypasses caching. Nonzero ledger bytes must convert to 1–1,048,576 decoded entries; other kinds bypass below one line. A cold read uses backing. Settings freeze at run admission; an idle replacement affects the next run. A standalone C++ ledger also accepts an optional row budget through its constructor or `TradeLedger::set_cache_rows`, including zero to bypass. An omitted ledger setting keeps the engine's provisional default byte cap of 67,108,864 (64 MiB, unmeasured), which holds 215,070 ledger entries with or without a report sink (`CacheDefaults::apply_ledger_cache`, `include/pineforge/cache_policy.hpp:119-124`); run begin applies it (`apply_ledger_cache`, `src/native_execution_consumer.cpp:3457`) |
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
| Trade ledger (`TradeLedger`), descriptor window | 64 rows (`kResidentRows`, `include/pineforge/trade_ledger.hpp:49`), and a fixed payload tail of the same size | 168 B per row descriptor (`kRecordBytes`), so 10,752 B for the rows and 10,752 B for the tail; the four strings of a row are variable | Retiring sink runs erase published rows and return complete head chunks, keeping at most one head chunk per extent plus the unsealed suffix; each head retains fewer than 4,096 B of the newest retired index and payload bytes per file (about 24 trade descriptors) until the next zero-fill block completes or the chunk holding them is returned; other runs retain 168 B plus text per closed trade |
| Trade ledger, percentage averages | One set of sums and counts for each of three row prefixes: the sealed rows, the rows before the descriptor window, and all closed rows | Three fixed folds and one row ordinal in `sizeof(State)` | Reads use the complete fold without reading rows. Rewinds and changes to the percent or profit sign of older rows may replay descriptors from the sealed prefix to preserve the original order of addition. |
| Trade ledger, read cache | Default cap: a provisional byte cap of 67,108,864 (`kDefaultLedgerCacheMaxBytes`, 64 MiB, not measurement-selected), which holds 215,070 occupied entries (840 full 256-slot pages and a clipped page of 30) with or without a report sink; an explicit row setting selects the finite row route instead (`kSinkCacheRows = kDefaultCacheRows` is its 65,536-entry legacy geometry; the row-setting ceiling `kMaxCacheRows` is 1,048,576). The ledger cap is policy-controlled: frozen host bytes for `PF_CACHE_KIND_LEDGER_CACHE` select the largest row count R with `R*kLedgerEntryBytes + ceil(R/256)*sizeof(void*) <= capacity_bytes`, including the private page directory. The host and standalone byte setters share `TradeLedger::cache_rows_for_capacity` (`include/pineforge/trade_ledger.hpp:81`); run begin applies the frozen policy through `CacheDefaults::apply_ledger_cache` (`src/native_execution_consumer.cpp:3457`), which gives an omitted setting `TradeLedger::set_ledger_cache_max_bytes` and an explicit one `TradeLedger::set_cache_rows` (`include/pineforge/cache_policy.hpp:119-124`). Zero bypasses; for an explicit host setting, nonzero values below one entry plus one pointer and values converting above the row ceiling are typed setting errors. Storage is private. While the ledger holds at most `cap` rows, row `n` owns slot `n` (one way), so the pages follow the rows (25,000 rows hold 98 pages, 7.8 MB, not the cap); once it holds more, a global ordinal chooses one four-way set (`global % ceil(cap/4)`, the last set partial when the cap is not a multiple of four) and a full set replaces the way touched longest ago. The change from one placement to the other, an append past `cap` or a rewind back to `cap` rows or fewer, drops every cached row and keeps the allocated pages. The first read creates `ceil(cap/256)` owning pointers, and the first touch of page `p` allocates `min(256,cap-256*p)` slots (`TradeLedger::cache_resident_bytes`, `include/pineforge/trade_ledger.hpp:166-172`). Page growth preserves entries through every page boundary (every 256 rows within the cap). Writes publish to backing before an optional cache fill. Retirement and a rewind invalidate every hot entry and release every optional page (the directory stays); the retained rows allocate their pages again by first touch, so allocated slots never exceed the cap. A directory or page allocation failure bypasses the cache: an explicit row setting stays bypassed for that ledger, while the byte default retries once the retained population has doubled since the failed attempt; reads, appends and replacements continue through backing. A copy of a ledger starts with a cold cache; a move hands over the whole cache, so the target is as hot as the source was and the source is left empty and cold with its declared policy | 312 B per slot (`kLedgerEntryBytes`: 168 B record, 16 B key and generation, 128 inline string bytes); up to 79,872 B per page, with the last page clipped to the cap. The charge `resident_cache_bytes(cap)` is `sizeof(TradeLedger)+sizeof(State)+cap*312+ceil(cap/256)*sizeof(void*)`: the default optional allowance is 67,108,864 B on LP64, of which the 215,070-entry default charges 67,108,568 B, comprising 67,101,840 entry bytes plus 6,728 table bytes (841 pointers); an explicit 65,536-entry cap charges 20,449,280 B, comprising 20,447,232 entry bytes plus 2,048 table bytes. The fixed base is separate. `cache_resident_bytes()` reports the fixed base, allocated directory and allocated pages once in cache resident bytes. The base includes the descriptor window, payload tail and zero-row read workspace; allocator overhead, returned owning Trades and explicit legacy materialization are excluded. Accounted allocation never exceeds the charge. The cap is independent of trade and bar counts | Not applicable (a cache over the retained rows) |
| Command journal | 2,048 events (`JournalStore::kMaxResident`, `src/native_order.cpp:1946`), in 32-event chunks (`kChunk`). Spilling stops when the incoming events fit or the resident count is at most 128 (`kKeepResident`, a stopping threshold rather than a floor) | Events own variable-size payloads. One journal prepared to spill also holds 163,880 B of transfer buffers: one 32,776 B write buffer and four 32,776 B reload buffers (`SpillStorage`, `src/native_order.cpp:2050`). The four decoded page slots hold the full values, including a large event's strings and opening lists | Each transfer holds up to 32,768 B of event data (`kSpillPageBytes`, `src/native_order.cpp:1951`) followed by an 8 B seal. A larger event gets one directory entry and spans as many transfers as needed. The final seal covers the directory record and all preceding page bytes. The journal verifies the whole page before decoding; for a spanning event it also checks each transfer again as it decodes |
| Order book | 4,096 rows | See the drain plateau below | Older rows |
| Command-store resident prefix / read cache | Up to five 64 KiB payloads, each with at most 128 direct-mapped lines in `ReadThroughCache`. Default K is `5 * (65536 + 128 * (ReadThroughCache::line_bytes(512) - 512) + 2048)` bytes (`CachedScratchBacking::kCommandScratchMemoryBytes`, `src/command_scratch_cache.hpp`): the slab includes all shared tags, pins and replacement metadata; the 2 KiB allowance bounds each decorator's fixed control. For another representable build default C = `kCacheBytes`, the same bound is `K = 5 * (C + floor(C/512) * (ReadThroughCache::line_bytes(512) - 512) + 2048)`. Owners are trade, dependency, exit, lazy dormant book and lazy retained-sequence index. Pages larger than the selected payload (64 KiB by default) or smaller than 512 B bypass it | Independent of extent and bars. For internal payload capacity C and page size P, N = floor(C/P) and optional slab bytes are `C + N * (ReadThroughCache::line_bytes(P) - P)`; control bytes are separate. Capacities are `std::size_t` and page ids are 64-bit; no capacity-sized array enlarges the fixed object when the default is raised. Zero, sub-page or unrepresentable capacity bypasses. The host policy supplies independent inclusive allowances for the supported owners. Optional slab allocation failure selects direct backing I/O. The former 330 KiB K did not include the shared cache's larger metadata and no longer applies | Each disk store holds its prefix in the same slab until its extent exceeds the selected prefix capacity, then spills the prefix once and lends the slab to the shared read cache. Shared tags are constructed only after the entire prefix has landed. Failed spills retain the authoritative prefix for rollback and retry. Direct mode still charges logical extent against the same byte budget. Attached arenas retain direct mapped admission |
| Id-table read caches | Defaults remain 192 KiB of page bytes **per adapter, not per engine** (`IdTableReadCache::kAdapterCacheBytes`, `include/pineforge/detail/id_table_read_cache.hpp`): the cohort AVL and exit-rank AVL use 64 KiB each, and erased minima and consumed cycles use 32 KiB each (data/index share one cache per pair store). Other instances default to zero capacity and allocate nothing. The detail constructors accept `IdTableReadCache::Policy{line_bytes, lines}`; defaults are 4 KiB lines and zero lines. Payload capacity is the product, independent of logical ids and backing extent. Typed `CacheCapacity` constructors and setup setters reserve the shared line metadata within the inclusive byte allowance and forward `Policy{4096, lines}`; zero and sub-line allowances bypass, and line counts are clipped only to representable allocation geometry. The existing byte-count constructors retain their 4 KiB alignment and 64 KiB ceiling. Each adapter uses the shared `ReadThroughCache` with direct mapping and immediate owner writes. Lazy optional-allocation failure takes the exact original backing read; a later logical read can retry allocation. Slab and arena paths bypass allocation and cache lookup, including unjailed regular-file arenas and inherited sealed memfds | The shared allocation is exactly `lines * ReadThroughCache::line_bytes(line_bytes)`, including payload, tags, pins and replacement metadata; the 192 KiB default names payload only. Add `sizeof(IdTableReadCache)` per instance (including the shared cache control), plus a 4 KiB stack transfer workspace per active read. Policies wider than 4 KiB also use one optional line-sized transfer allocation, separately counted; its allocation failure also reads directly. No separate private tags or payload cache remain, and no cache allocation grows with ids. One adapter owns each enabled cache; no sharing across threads. Every write reaches the file immediately; overlapping writes invalidate before I/O, appends invalidate from the old tail page onward, and index growth, clear, moves and backend changes invalidate all lines. Writes spanning more pages than the configured slots conservatively invalidate the following pages of that file too. These are configuration/layout bounds, not measurements | Not applicable (copy-in/copy-out reads over private disk files; formats and logical folds unchanged) |
| Scratch files that request cache discards | 64 KiB of clean reads between discard requests (`ScratchFile::kCacheBytes`, `include/pineforge/detail/scratch_file.hpp:176`); writes use the configured batch size | On Linux the discard is advice to the operating system. It does not guarantee a limit on the pages in memory. The default map store does not request it | Not applicable |
| Report sink writer | a fixed 64 KiB buffer; a record line may not exceed 1 MiB | Counted in bytes | The sink file or stream |
| Position-tail read window | one fixed 64 KiB window | Counted in bytes | The position tail: a 30-byte footer plus the entry id per trade |
| Cohort id table | Rows kept in memory: at most twice the rows left by the last spill pass, plus 64, plus the rows pinned by live exposure or an outstanding reference (`DiskResidentIdTable::spill`, with the floor `kSpillFloor` of 64). That is not a bound in terms of live rows. A bounded scratch run refuses additional live (non-spillable) cohorts with `scratch_capacity_exceeded` if it exceeds the host's optional live-ID limit. The rows that hold an opening or live units are also tracked in an ordered set, one map node each. `DiskResidentIdTable::find` checks the resident directory first; misses use the AVL index, whose disk reads use the id-table page cache above. `exit_rank_keys_` is a separate plain `DiskIdTable`. The id-pair store's index file starts at 64 slots and doubles when it grows (`kInitialSlots` and `grow_index`, `include/pineforge/detail/id_pair_store.hpp`) | Not measured | The scratch-backed ordered tree |
| Cohort roster (native working-request core, `cohorts_`) | One in-memory map node per cohort that holds a live origin: `WorkingRequestCore::cohort_add` inserts it and `cohort_remove` erases it with its last origin (`src/native_order.cpp`), and nothing checks the map's size. The roster follows live origins, including resting orders, and open lots. No engine constant caps open lots in the default profile: `pyramiding` is the script's own input, it limits same-side entries only when above 0 and does not cap `strategy.order`, and the native `max_open_lots` is optional and left unset by the Pine projection (`src/source/pine_adapter.cpp`). A bounded scratch host can cap live Pine cohort IDs; the cap does not limit origins within any one cohort | 96 B per open lot with one origin (estimate: the map node plus one `RequestHandle`, allocator headers not counted), which is 393,216 B (384 KiB) for 4,096 cohorts of one origin each; every further origin of a cohort adds one `RequestHandle` and vector growth. Measured on one run, trades equal to a build without the counter: 268 open lots at 10,000 bars and 269 at 100,000 bars (25,824 B; that plateau is most likely that script's own sizing, not a cap), and at most 2 on a script that adds and closes one lot per bar (10,000 and 35,000 adds), so it does not follow the bar count or the closed-trade count; the row is freed on close | Does not spill |
| Cohort-target index (native consumer) | Up to 4,096 rows: `kCohortOpeningIndexBytes` (64 KiB, a constant with no setter; production code uses the constant) divided by the row size, applied in `read_indexed_cohort_target` (`src/native_execution_consumer.cpp`). Reserved once, on the first indexed cohort read, even for a few lots; kept across commands and run begin; held until the native consumer is destroyed, so a reused engine run object keeps it. | 16 B per row, so 65,536 B (64 KiB) per native consumer (one per engine run object), independent of bars, trades and lots | Does not spill: above 4,096 open lots, and in the other fallback cases, the original reader answers instead |
| Report artifact I/O windows (`run_json`, unjailed route) | The per-run 6 MiB default budget reserves the final report's 1 MiB window first, then equity/trade spools and open/close/event columns. Each declared series adds a 64 KiB window after those six fixed files; the sink reader has a separate 64 KiB page. Sizes are defaults, not refusals. | At most 6 MiB + 64 KiB × S + 64 KiB for S declared series, independent of bars, trades and report size. Series are unlimited by default; `--limit-output-series N` applies before creation and bounds S by N | Disk-backed temporary files; the windows are the resident part |
| Placement table (retained placement rows) | not a constant. It holds the live rows plus the rows the retirement rules pin, one heap node each; retirement erases the rest every bar, so it grows only for the patterns in the dormant-leg and settled-family rows below | Not measured (`sizeof` of a placement snapshot plus its node was not compiled) | Not applicable |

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
the longest id in bytes (at most 64 in the bounded profile: the id checks run only when the table slab exists, because `preflight_keys` at `include/pineforge/detail/id_pair_store.hpp:277-278` and `preflight_joined_single` at `include/pineforge/detail/id_pair_store.hpp:326-328` return at once without one, and the cohort table checks for a slab in `DiskIdTable::require_id_size`), `Q` distinct id pairs (`D x D` at most), `R`
successor-root rows and `E` stored equity points. The per-store figures below
are logical peak bytes before the arena's 1 MiB chunk rounding. They are
derived by hand in [the arena bound](../design/arena-bound.md), which also
gives the rounding and the three command stores that this table leaves out.
That derivation is authored and not certified on the corpus.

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
ledger window adds a fixed `10,752 + 10,752 = 21,504` bytes of heap, and the
spilled rows add `168 x 1,000 = 168,000` bytes of scratch plus their text.
These are hand-derived logical peaks, not an allocation or RSS measurement,
and they exclude the engine's own objects, the strategy's containers and the
input bars.

**The table slab.** With the `bounded_memory` backend the historical id tables
live in one slab prepared before the run. Its size, for a finite batch of
`S` input bars under the default manifest, is:

```text
slab bytes = 4096 x ( 14924 + ceil( 32 x S / 4096 ) )
```

The fixed `14924` pages (61,128,704 bytes) hold the erased, consumed, cohort and
exit-rank regions at their policy maxima, and `32 x S` bytes is the successor
root region. For `S = 100,000` the slab is `4096 x (14924 + 782) = 64,331,776`
bytes. The jailed profile charges this slab and the inherited arena together;
[Scratch tables](@ref scratch_tables) has the full table.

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
valid bypass setting. Cache kind zero
is reserved and rejected as unknown. The `PF_CACHE_KIND_` values in
`pineforge.h` form an append-only vocabulary numbered 1 through 19; new kinds
use the next unused value. A kind whose cache a later release deletes remains
accepted as a documented retired no-op; it never becomes an unknown-kind error.
The current nineteen kinds all have active store mappings.

Every capacity is in bytes. `PF_CACHE_KIND_LEDGER_CACHE` (value 1) includes
decoded entries and the private page directory. It selects the largest row
count R satisfying
`R * TradeLedger::kLedgerEntryBytes + ceil(R / 256) * sizeof(void*) <= capacity_bytes`.
The entry width is 312 bytes and each page pointer is 8 bytes on LP64.
Both host and standalone byte settings use `TradeLedger::cache_rows_for_capacity`
(`include/pineforge/trade_ledger.hpp:81`). Explicit zero selects the engine's existing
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
This setter adds no environment variables or JSON limits.

| Supported cache owner | C++ policy field | Default |
| --- | --- | --- |
| Decoded ledger cache (`PF_CACHE_KIND_LEDGER_CACHE`) | `ledger_rows` when set, else `ledger_cache_max_bytes` (entry and private-directory bytes) | 67,108,864 B on LP64 when omitted (a provisional, unmeasured default), which holds 215,070 entries with or without a report sink: 67,101,840 entry bytes plus 6,728 B of page pointers (an explicit 65,536-entry setting charges 20,449,280 B: 20,447,232 entry bytes plus 2,048 B of page pointers) |
| Trade scratch, dependency scratch, source exit scratch | `trade_pages`, `dependency_pages`, `exit_pages` | 64 KiB per owner |
| Projection-owned exit service | `projection_exit_pages` | 64 KiB; separate from the platform-page source exit service |
| Dormant-book derived index and retained placement sequence index | `book_pages`, `retained_sequence_pages` | 64 KiB per owner; the book's decoded live rows are separate |
| Cohort AVL and exit-rank AVL | `cohort_id_pages`, `exit_rank_pages` | 64 KiB each; decoded cohort residency is separate |
| Erased minima and consumed cycles | `erased_minima_pages`, `consumed_cycle_pages` | 32 KiB each, shared by that owner's data/index files |
| Position-tail read window | `position_tail_pages` | 64 KiB in 16 complete 4 KiB pages, plus one shared metadata charge per page |
| Successor-root, group-receipt and chain-segment read caches | `successor_root_pages`, `receipt_tail_pages`, `chain_segment_pages` | 64, 64 and 16 fixed-width payload rows respectively; pending write batches are separate fixed transaction workspace |
| Ordinary report-sink metric curve reader | `equity_curve_pages` | 2,730 complete 24-byte point lines, plus a fixed 65,520-byte sequential block workspace charged by `cache_control_bytes()`; zero capacity turns the cache off, so each lookup reads one point (about eight backing reads per point of a report); the writer's retry batch is separate mandatory workspace |
| Numeric Series/rings, HeldHistory, extrema and WMA windows constructed by the run | `ta_history_pages` | Existing owning logical window; finite allowances select backed numeric pages |
| Native-day trade-day/week/month columns | `feed_calendar_pages` | 256 KiB inclusive per column |
| Recorded request tapes installed without an explicit C++ capacity | `recorded_series_pages` | 256 KiB inclusive per tape |

Allowances include the ledger's private entries and page directory or other
caches' optional line payload, tags and replacement/pin metadata;
fixed control state and mandatory transfer/transaction workspaces are
accounted separately.
An explicit capacity on either C++ recorded-tape setter takes precedence
over `recorded_series_pages`, including zero or the internal-default value.
Omitting the capacity selects the admitted run policy at each preparation;
replacing the tape without a capacity restores that inheritance. See
[Feed projection readers](../feed-projections.md).
In particular, host tail allowances size committed-row read caches only;
they do not also resize the 64/64/16-row pending write batches. The retained
sequence owner reuses one optional slab for its prefix and read phases.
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
other TA buffers, nonnumeric Series and raw caller-owned feeds are outside
the supported kinds above.

Scratch-table manifest maxima and the command arena's 1/16 share remain
admission quantities, separate from cache policy. The defaults below let a
host add up the existing owners and workspaces; see
[Fixed resident bounds](#memory_fixed).

| Kind of store | Default budget | Resident memory at that budget |
| --- | --- | --- |
| Trade ledger | Descriptor window of 64 rows; private read cache defaults to a provisional byte cap of 67,108,864, holding up to 215,070 occupied entries, with or without a report sink. Hosts control its inclusive entry-and-directory byte cap through `PF_CACHE_KIND_LEDGER_CACHE`, within the existing 1,048,576-row setting ceiling; zero bypasses. Placement (a slot per row up to the cap, four-way sets beyond it) uses pages of at most 256 slots, clipped to the cap, allocated on first touch and all released when a retiring ledger seals or a rewind invalidates its hot entries. A directory or page allocation failure bypasses the cache (an explicit row setting for the ledger's lifetime, the byte default until the retained population has doubled since the failed attempt); backing reads and writes continue | 21,504 B for the window and its tail, plus a default optional allowance of 67,108,864 B on LP64, of which it charges 67,108,568 B (67,101,840 B of entries and a lazy 6,728 B pointer table); `resident_cache_bytes(rows)` at the default's 215,070 rows charges entries and table plus `sizeof(TradeLedger)+sizeof(State)` (which already includes the window, tail and zero-row read workspace). `cache_resident_bytes()` counts only allocated pages and the directory above that base, once; accounted allocation never exceeds the charge |
| Command journal | 2,048 resident events; spill stopping threshold 128 | Not a constant per event; plus 163,880 B of transfer buffers per journal once it prepares to spill |
| Placement rows | No budget: the live rows plus the rows the retirement rules pin | Not measured |
| Id tables | Cohort table: resident rows follow the spill rule above (at most twice the rows left by the last pass, plus 64, plus pinned rows). Bounded scratch has no separate live-ID limit by default; the historical `U/B_U` maxima still apply. The disk index is read through a 64 KiB window per scratch file | 64 KiB per file; bounded scratch keeps the index in its fixed slab |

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

| What | Grows with | Where it lives | Fix |
| --- | --- | --- | --- |
| C/C++ or Python host with no sink, including jailed Python without `--report-sink-fd` (the default route of the C API): equity curve | `N`: 24 B per script bar plus vector spare capacity, then another 24 B per bar for the owning FULL report copy when the default FULL report is built, plus the whole report text held until written (`O(output)`, about one byte of resident text per stdout byte on the jailed route; see [Report memory](#memory_sink)); sources in [Report memory](#memory_sink) | Heap | Install a report sink (no bounded default route exists in this release); account for disk scratch or jailed arena memory as above |
| Same route (no sink): closed trades | `T`: 168 B plus text per trade | Scratch, with 64 descriptor rows resident and a read cache of up to 215,070 entries by default (312 B each, in 256-slot pages allocated on first touch plus a lazy 6,728 B pointer table on 64-bit targets); the FULL report built from them is `O(T)` heap | Install a report sink |
| Default report sink route (native or Pine host, history streamed or not) | Equity-report buffers are bounded (an editable tail and one 64 KiB writer batch, plus bounded metric-read windows); the ledger has 64 descriptor rows and a policy-controlled private read cache with a default cap of 215,070 entries (a provisional 64 MiB byte cap), in pages allocated on first touch (67,101,840 entry bytes at most, plus the fixed ledger/State base and a lazy 6,728 B pointer table on 64-bit targets). Closed-trade rows below the published base are released only with an explicit no-history capability and a streamable policy (a read below the base then refuses with `engine_invariant`); retirement also releases the ledger's cache pages, which the retained rows allocate again by first touch; otherwise the full history is kept (`O(T)`). The trailing block of rows that share the last exit time stays resident only when history is streamed (`K` lots closed at one time, `O(K)`). Binary curve scratch grows at 24 B per script bar; `E` output and the default path route's JSON artifact also grow | Disk scratch without an arena; RAM-backed scratch in the jailed arena, plus resident buffers and the sink file or stream; sources in [Report memory](#memory_sink) | Not applicable |
| Pine product host (`PineStrategyHost`) | It cannot select `STREAMED` or `SUMMARY_ONLY`. With a sink installed and the default report mode (the legacy route) its resident equity buffers and ledger cache are bounded as in the row above: the curve through the scratch writer (`ScratchCurveWriter` at `src/engine_report.cpp:1575`), selected by the Pine host's report policy (`KernelRecordedAtHostMarks` at `src/source/pine_adapter.cpp:3842`) and the install condition (`report_policy` at `src/engine_report.cpp:1569`); and the ledger at 64 descriptor rows (`kResidentRows` at `include/pineforge/trade_ledger.hpp:49`) with its policy-controlled private read cache allocated lazily and defaulting to 215,070 entries (a provisional 64 MiB byte cap). Adapter state (placement rows, settled bracket families, script containers) is separate and has its own rows below | Resident equity buffers and ledger cache bounded; curve scratch grows on disk or in the jailed RAM-backed arena; adapter state as the rows below | Not applicable |
| A touched dormant leg that is re-issued | One placement row per re-issue, until the position cycle ends or the origin closes; an untouched re-issue with the same exit id replaces its row in place | Heap | Planned, with no release date |
| Settled bracket families | One fixed record per archived family, which grows with `T` on a bracket strategy; not measured | Heap | Not scheduled |
| Pending-book reads | `R`: `O(R^2)` for a size or a late indexed copy, `O(P R^2)` for a full indexed walk of `P` projected rows, up to `O(R^3)` when `P = R`; this is time, and it was already so in v1.6.3 | CPU | Planned, with no release date |
| Cohort lookups | A cohort lookup was `O(1)` before 1.7.0 and was `O(resident rows + log of the id population x key length)` per call in 1.7.0. Since 1.8.0 a lookup of a resident cohort is `O(log r)` in the number `r` of resident rows, without allocation or disk | CPU, plus scratch reads | Partly fixed in 1.8.0: a full close on N owners seeks the scratch index 2N+1 times (it was N(N+1)/2), and the walks that need only the cohorts holding an opening or live units no longer visit every pending-only cohort. Not fixed: the per-bar retire pass is still proportional to the resident rows, and a close event is still quadratic in N in in-memory work, so in the release's own measurement a dense script (many pending orders) did not finish within 600 s at 10,000 bars and above, and a script with many orders and few ids was only 12.5 to 16 percent faster at 30,000 to 100,000 bars; no release date for the rest |
| Pending orders that never fill | `R`: about 2.5 kB each on dense scripts (the release notes' known limit) | Heap | Planned for a later release, with no date |
| Closed-trade reads from a script | `O(T)` per call, one scratch read per older row; not measured | CPU and scratch I/O | Planned, with no release date |
| The strategy's own containers (arrays, strings, maps, matrices, user-defined types, series and indicator history, drawing objects) | What the script stores | Heap and, for paged containers, the script store. A Pine map stores its entries, key index and string payloads in the store; maps of container handles also keep a table on the heap | Maps have used paged storage since 1.8.0. Ordinary map reads and writes now leave frequently used disk pages available in the operating system's cache |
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

Hosted callers read both cache families through the additive
`pf_report_cache_stats(s, &resident_bytes, &allocation_bypass_count)` export,
after report finalization and before strategy release. `run_json` writes
`diagnostics.cache_resident_bytes` only when the getter reports a positive allocation bypass count. This is the
current live command-cache control/slab and ledger workspace/directory/page
total, not arena claims, backing extents or a sum of cache peaks. The production
sink is `RunCacheDiagnostics::resident_bytes` in `src/run_cache_diagnostics.hpp`:
each live allocation owner registers one reader; the ledger reader uses the
same `State::cache_resident_bytes` formula as `TradeLedger::cache_resident_bytes`.
There is no second ledger byte counter or charge for the command core's borrowed
slab. Embedded registrations allocate nothing and detach when their owner or
sink dies; a new admitted run detaches previous registrations and resets events.

When optional command-slab or ledger-directory/page allocation fails,
`diagnostics.cache_bypass_reason` is `"alloc_failed"` and
`diagnostics.allocation_bypass_count` is the run's total number of sticky
allocation bypasses, including released command owners. All three fields are absent
at zero. Explicitly disabled caches add no failure event. Older modules without
the getter omit all three fields. Existing C ABI structs, including
`pf_report_sink_diagnostics_v1`, stay unchanged at ABI 5.

See [Run-failure codes](@ref run_failure_codes) for the arguments and the
retry rules.
