# PineForge Docker runtime — tutorial image

> **Tutorial / reference image.** Same spirit as `tutorial/` — a
> minimal, end-to-end example you can copy and adapt. Production
> deployments will want their own image (smaller base, pinned
> libpineforge version, hardened entrypoint, image signing, etc.).
> Use this one to learn the inputs/outputs and as a starting point.

Self-contained image for backtesting a PineScript v6 strategy against an
OHLCV CSV. The image bundles the **`pineforge-codegen` transpiler** (pip,
source-available), so you can mount a `strategy.pine` directly — it
transpiles → compiles → runs locally, **no hosted API, no API key, source
never leaves the container**. A pre-transpiled `strategy.cpp` is still
accepted for back-compat. JSON report on stdout, build/transpile noise on
stderr.

This checkout documents the **2.0.2 release**, pairing engine 2.0.2 with
codegen 2.0.2. [CHANGELOG.md](../CHANGELOG.md) lists what changed. The
harness uses checked settings when the strategy exports that API.
Use the same-version engine/codegen pair, regenerate the C++ and
relink; an older image keeps its own harness behavior.

## Pull (prebuilt)

This repository's workflows publish no image. The prebuilt image of this
harness is the release hub's, `ghcr.io/pineforge-4pass/pineforge-release`:
pineforge-release builds it from an engine release's static-lib tarball
with a pinned `pineforge-codegen` (the `engine<E>-codegen<C>` tag names the
pair; same-version pairing starts at 1.0.0), for Linux `amd64` and `arm64`.

```bash
docker pull ghcr.io/pineforge-4pass/pineforge-release:latest
# or pin a hub release (its own X.Y.Z) or an engine/codegen pair:
docker pull ghcr.io/pineforge-4pass/pineforge-release:X.Y.Z
docker pull ghcr.io/pineforge-4pass/pineforge-release:engine2.0.2-codegen2.0.2
```

A stable release is tagged `X.Y.Z`, `X.Y`, `latest`,
`engine<E>-codegen<C>` and `sha-<short>`; a release candidate only its exact
version (for example `1.0.0-rc.1`), `engine<E>-codegen<C>` and
`sha-<short>`, never `latest`.

## Build (from source)

This tree keeps the harness the image runs (`docker/entrypoint.sh`,
`docker/run_json.py`) but no Dockerfile: the engine is a library and its
release builds no image (#38). The image's Dockerfile is pineforge-release's
`docker/Dockerfile`. It vendors this harness from the pinned engine release,
fetches that release's static-lib tarball, and adds `g++`, Eigen, `python3`
and the `pineforge-codegen` transpiler; clone that repository to build the
image yourself.

The examples below call the image `pineforge`: tag the pulled one that way
(`docker tag ghcr.io/pineforge-4pass/pineforge-release:latest pineforge`) or
write its full name.

Release 1.8.0 adds two diagnostics to every successful executed
report from this harness, including ordinary and selected array reports,
named-sink reports and FD small reports:
`diagnostics.run_profile` is exactly `"unjailed"` or `"jailed"`, frozen at
startup from `--profile` or `PINEFORGE_RUN_JSON_PROFILE` (CLI wins; default
`unjailed`). `diagnostics.scratch_arena_jailed` is boolean `true` only when
the host used the jailed profile and native arena admission succeeded;
unjailed runs report `false` even with an attached arena.

The marker records the checked host profile and successful native admission.
It is not independent OS jail proof or a fresh backend query at report time;
off Linux admission accepts any attached arena. Neither arena sizes nor
`PF_SCRATCH_ARENA_JAILED=1` sets it. Consumers requiring the policy must
require exact `"jailed"` and boolean `true`, refusing absent or malformed
values. Older reports remain readable by the replay converter without
inferring these fields. Capabilities, validation-only documents and failure
lines carry neither field.

In the jailed profile, `--limit-live-order-ids N` sets an optional maximum
for simultaneously active order IDs. Zero removes
this limit. To keep the
former live limit, pass `--limit-live-order-ids 4096`. Passing this option,
including zero, requires a strategy library that exports
`strategy_set_scratch_live_order_ids_limit_v1`. Omitting it uses the library's
default: no separate limit in the new runtime, 4,096 in the previous one.

`diagnostics.warnings` is present only when the library's optional
`strategy_get_run_warnings` getter returns a nonempty list of objects with
`code` (string) and `args` (object). It includes
`request_timeframe_not_multiple` with `input_tf`, `requested_tf` and `sec_id`: a request
whose periods can end inside one of the run's bars, as a month does inside a week,
and `request_bars_not_loaded` with `symbol`, `requested_tf`, `input_tf`, `sec_id` and
`hint`: a request finer than every bar the run was given, whose value is `na` and whose
array is empty. To give either request its bars, pass a CSV of finer bars with
`--aux-security-feed` and its timeframe with `--aux-security-input-tf`; the
container looks for none by itself. The harness
preserves unknown warning codes and their arguments. Older libraries and
runs without warnings keep the earlier report shape and bytes. These warnings
do not enter sink records or fingerprints.

`diagnostics.converter_warnings` has what the converter warns of in the `strategy.pine` that the
container has converted for the run: `code`, `line`, `column`, `message` and `hint` of each warning,
in the order of the script. If there is none, the report has no such key
([report schema](../docs/pages/report-schema.md)).

`quantity_step_missing` appears once if the strategy defaults to a percent of
equity or a cash amount after overrides and the run has no quantity step.
`args.default_qty_type` is `"percent_of_equity"` or `"cash"`. Without a step,
sizes keep six significant digits and can differ from the chart. Give the
instrument's step in the `--syminfo` JSON file, for example `{"mincontract":0.001}`
or `{"mincontract":1}` for whole units. An explicit `qty_step` takes precedence.

`symbol_facts_by_default` appears once if a Pine run uses any symbol defaults.
`args.facts` names only the missing facts and their values, and `args.hint` says
how to give them. For example,
`{"session":"24x7","mintick":0.01}` means the run used round-the-clock hours
and a price step of 0.01. Give `session`, `timezone`, `mintick`, `pointvalue`
and `currency` in the `--syminfo` JSON file. An explicit default counts too.
For the price step you can also give `pricescale` and `minmove` together. A
`variable_tick_size` table doesn't give a script its step.

`bars_outside_named_hours` appears once if an intraday chart bar opens
outside the session on a trading day. `args.session` gives the hours the
run used and `args.hint` says what to do. A chart with bars before the open
or after the close gives
`session` in the `--syminfo` JSON file the hours the chart covers and sets
`session_kind` to `extended`, for example
`{"session":"0400-2000","session_kind":"extended","regular_hours":"0930-1600"}`:
a day then begins with the first early bar. A requested day, week or month and
`session.ismarket` go by the `regular_hours`, as do `session.ispremarket`,
`session.ispostmarket`, `session.isfirstbar_regular` and
`session.islastbar_regular`. Without them every bar counts as a regular one.
Setting `extended_hours` alone does not do this.
A chart of days, weeks or months that is joined from shorter bars leaves out the bars
outside the session. The warning then also has `args.bars`, how many of them there were,
and `args.hint`. With `session_kind` `extended` the chart holds every bar, and so it does
without the warning on hours with a night apart from the day, such as
`1500-0500,0845-1345`.

`bars_stamped_at_their_end` appears once, in the place of `bars_outside_named_hours`,
if the script reads another symbol and the chart's bars of minutes or hours carry the
time of their end: none opens with the session, the last one of a day stands at the
close, and the first one stands one bar behind the opening. Every bar then saw the
other symbol one bar ahead, so the results can't be trusted. Give each bar the time of
its opening: take its own length off. The last bar of a day can be shorter than the
others. `args.first_time` (`hh:mm`) is where the first bar of a day stands and
`args.minutes_late` how many minutes that is behind the opening of `args.session`.
In hours without a close, such as `24x7`, the stamps don't show it: compare a bar of
the file with the exchange's chart. The prices of a finer feed
([below](#auxiliary-bars-for-the-chart-symbol-pineforge_aux_security_feed)) show it on
any hours, also without another symbol. The times of the chart's bars are one bar late
then, and requests show prices from behind a bar's close; `args` has no `first_time`
and no `minutes_late`.

`other_symbol_beside_daily_bars` appears once if the script reads another symbol
without lookahead, the chart's bars last longer than an hour and the run was told
no day off and no short day. Such bars don't show that the market closed early on
a day, and on it the script saw prices of the other symbol up to the usual close.
Name all days off in `session_holidays`, also those of the same year ahead of your first bar, such as
1 January, and all short days with their hours in `session_corrections`. Once one is named the warning
is gone ([below](#instrument-metadata-pineforge_syminfo)). `args.session` gives the hours the
run used, `args.symbol` the first other symbol, and `args.hint` also says if an order of
the script can fill in that same bar. The warning doesn't appear if you gave hours without
a close, such as `24x7`, or if both symbols have the same hours in the same time zone. If
you never gave the chart's hours, it can appear with other words on a chart of single
days: each daily bar goes on to midnight then, in UTC if you gave no time zone, and shows
the other symbol up to there, hours behind the close of your market. Give `session` and
`timezone` in that case.

`other_symbol_stamped_late` appears once if the script reads another symbol's days, weeks or
months with lookahead and their stamps lie inside its trading day, such as at midnight beside
the hours `1800-1700`. The script then saw each bar only from its stamp on, `args.minutes_late`
behind the opening `args.opens`, because a file can also cut its bars there. Stamp each bar at
its opening, or give each of its days a `time_close`. `args.symbol`, `args.timeframe` and
`args.stamp` name the first such bar, and `args.session` gives the hours of that symbol.

`other_symbol_stamped_early` appears once if the script reads another symbol's days, weeks or
months with lookahead, a bar of them is stamped while that market is shut, such as at 17:00
beside the hours `1800-1700`, and a chart bar opens before the market does. One of a day or
longer counts only if it ends before that, too. The script then saw the bar from its stamp
on, `args.minutes_early` ahead of the opening `args.opens`. Stamp each bar
at its opening to see it only from there on. The other `args` are those of
`other_symbol_stamped_late`.

`days_cut_elsewhere` appears once if a request reads the exchange's own bars of days,
weeks or months, the midnight of another place, such as 16:00 UTC for Taiwan, cuts them
inside the trading hours, and the run can't read them so. The script could then see a
price up to a day, a week or a month too early, so the results can't be trusted. Where
the prices of the run's own bars show the cut, each bar lasts from its stamp to the next
one, and nothing warns. If no price and no volume shows which hours such a bar holds, as
in a file from another source, the results may be right: `args.hint` says how the run
reads the file. Leave the file out, and the run makes its days, weeks and months
from the chart's own bars. Or cut the file where the hours open. `args.cut_at` is the
time at which the file cuts its bars, `args.timeframe` that of the file, `args.session`
gives the hours the run used, and `args.hint` names the opening. The code also appears if
the opening prices show that such a clock has written the stamps alone and the run counts
the bars for another trading day. And it appears if the run's own daily bars are cut like
that and the exchange's own week or month ends inside one of them: it shows a day too early
then. Hand in days, weeks and months that begin where the hours open.

When a run has ended well, its warnings of a wrong or untold day
(`bars_on_unlisted_day`, `bars_on_unnamed_day`, `bars_outside_named_hours`,
`bars_stamped_at_their_end`, `bars_stamped_on_another_date`, `chart_bars_stamped_ahead`,
`closing_print_before_day_off`, `dates_named_by_day_session`, `days_cut_elsewhere`,
`days_missing_in_daily_file`, `days_off_not_named`,
`days_stamped_at_a_close`, `days_without_last_bar`,
`exchange_bars_stamped_at_a_close`, `file_refused_before`, `filled_rows_on_days_off`, `holidays_counted_as_days`,
`listed_days_begin_late`, `listed_days_end_early`, `no_bars_outside_regular_hours`, `other_symbol_beside_daily_bars`,
`other_symbol_beside_unlisted_day`, `other_symbol_stamped_early`,
`other_symbol_stamped_late`, `session_cut_at_midnight`, `untold_days_without_bars`,
`weekday_without_bars_counted` and `whole_session_on_day_off`), those of a price step that nobody
named or that is too coarse
(`price_step_not_given` and `price_step_too_coarse`), those of a C++ program's closes without a number (`closes_count_as_one` and
`entry_served_by_earlier_close`), that of an account without a rate from the symbol's currency
(`account_currency_rate_missing`), that of an account that can't pay for more than half of the entries
(`entries_not_paid_for`) and that of entries smaller than the symbol's smallest quantity
(`entries_below_smallest_quantity`) stand on the screen (stderr), too, one line each with the words of `args.hint`;
`--diagnostic-max-bytes` counts them like every other message.

`session_cut_at_midnight` is the first of them, because no day of such a run can be trusted. Its
sentence also stands ahead of the figures in the report, as `read_first`
([below](#output-schema)).

What the converter warns of in `strategy.pine` stands on the screen as well, ahead of the run. A
warning of something that can move a value or a trade, or that the run lacks, has a line with its
code, its place and its advice. All the calls that only draw or alert share one line:

```text
[pineforge] 3 calls that only draw or alert have no effect in a backtest: plot, alert
[pineforge] warning PF-W1520 at strategy.pine:3:8: syminfo.root is na unless the run declares a value for "root" in its symbol metadata.
```

If the same words hold for several places, one line names the first three of them. The screen gets
20 lines at most, and no more than a quarter of what `PINEFORGE_DIAGNOSTIC_MAX_BYTES` allows. One more
line then says how many warnings are left out. The report has them all, in
`diagnostics.converter_warnings`. A warning never changes the exit code.

For direct `run_json.py --report-sink-fd N` execution, these diagnostics stay
in the small success JSON on stdout; native `pf-report-sink/v1` records go to
the inherited stream N. The launcher supplies and drains that endpoint;
Python closes its owned descriptor before publishing the success document.
The new fields do not change sink records, receipts or fingerprint versions.

With `--report-sink-format 2` the stream, or the file of `--report-sink PATH`,
is a [result file](../docs/pages/result-file.md) instead: the same rows in small
binary blocks, and behind them the success document itself. The document names
the file's rows and check sum in `report_sink`, for a stream too.

## Run

```bash
docker run --rm \
  -v $(pwd)/strategy.pine:/in/strategy.pine:ro \
  -v $(pwd)/ohlcv.csv:/in/ohlcv.csv:ro \
  pineforge > report.json
```

A container started with `--read-only` needs a folder on a disk, because a run
writes its temporary files there and refuses a folder in memory such as
`--tmpfs /tmp`. Add `--mount type=volume,dst=/var/tmp -e TMPDIR=/var/tmp`.

Mount points (provide exactly one of `strategy.pine` / `strategy.cpp`):

| Host path        | Container path        | Required | Notes                             |
| ---------------- | --------------------- | :------: | --------------------------------- |
| `strategy.pine`  | `/in/strategy.pine`   | preferred | PineScript v6 source; transpiled in-container |
| `strategy.cpp`   | `/in/strategy.cpp`    | back-compat | Pre-transpiled PineForge translation unit (used only if no `.pine`). Must pass the bundled codegen allowlist. The host must set `PINEFORGE_STRATEGY_CPP_SHA256` to the SHA-256 of those exact bytes unless `PINEFORGE_ALLOW_UNATTESTED_CPP=1` (local trust only; a hosted caller must never set it). |
| `ohlcv.csv`      | `/in/ohlcv.csv`       | yes      | `timestamp,open,high,low,close,volume`, or TradingView's "Download chart data" file as it is: `time` (UNIX seconds, or dates with a time and an offset, also with a blank in place of the `T`) in place of `timestamp`. `timestamp` is the time at which the bar opens. A file of minutes or hours that stamps its bars at their end shows another symbol's prices one bar early. Without a volume (an empty cell, or no such column) a bar's `volume` is na; TradingView writes the column only when the volume is shown on the chart |

The entrypoint copies mounted C++ into its work directory. It verifies that
copy against the host's digest, checks it with the same allowlist used for
Pine translation, and compiles the copy. The local opt-out skips only the
digest check. Empty or whitespace-only source, a finding from the allowlist,
or an allowlist check that cannot run stops the request before compilation.

The container compiles the strategy first, whatever limit is set for the run. The largest of 29 public
strategies took 512 MiB and 7 seconds for that. [With a disk](../docs/pages/memory-management.md#compile-in-a-step-of-its-own-memory_compile)
256 MiB are enough and take a minute, without one 384 MiB. A longer script needs more.
`PINEFORGE_MEMORY_PLAN=1` prints how much memory the run itself needs, in the place of the run.
`PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES=auto` then keeps the run and its files inside the container. See
[the size of a container](../docs/pages/memory-management.md#give-a-run-a-container-of-the-right-size-memory_container).

### Check the compiled strategy before loading

A trusted parent can set `PINEFORGE_STRATEGY_SO_SHA256` in the engine
process's environment to the expected SHA-256 of `strategy.so`, as 64
hexadecimal digits. `run_json.py` checks it before opening the library,
including for a `--capabilities-json` probe. A mismatch or unreadable,
empty or nonregular file returns `strategy_library_incompatible` with
`reason: load_failed`. An empty or malformed digest returns
`run_request_invalid` with `option: arguments`. Omit the variable to use the
usual loader and ABI checks.

For a two-phase run, supply the expected digest from the trusted wrapper
when launching phase 2. Keep the library and its path stable through the
load, for example with the read-only work directory described below. The
digest check covers the strategy file; process isolation remains the primary
boundary.

### Two-phase run

Set `PINEFORGE_BUILD_ONLY` to exactly `1` or `true` and
`PINEFORGE_WORK_DIR` to the absolute path of an existing empty directory
created by the caller. Phase 1 performs the normal source resolution,
attestation, C++ allowlist checking, translation, compilation and selected-window
inventory binding, then writes `engine-step.json` and exits 0. Its stdout is empty; stderr ends
with `[pineforge] build complete; engine step not started`. The engine has
not run. The caller owns this directory and its eventual cleanup. The
build-only checks and manifest publication live inside `entrypoint.sh`,
using inline Python and its standard-library JSON module.

Other build-mode values, including unset, empty, `0`, `false` and `yes`, leave
build mode off. A set `PINEFORGE_WORK_DIR` with that mode off is refused with
status 4 and one `run_request_invalid` JSON line, option `work_dir`.
Build mode requires an absolute existing empty directory that is writable
and searchable by the caller and is not a symlink: a relative path,
file, missing directory or directory containing even a hidden entry is
refused before building, with status 4 and one `run_request_invalid` JSON
line whose `args.option` is `work_dir`. Nothing in that directory is replaced.
Both build mode and `PINEFORGE_TRANSPILE_ONLY` being on is refused with
status 4, `run_request_invalid`, option `arguments`, naming both variables.
Transpile mode is on for exactly `1` or `true` too.

The manifest is one ASCII-escaped JSON object with schema
`pineforge-engine-step/v1`, atomically published with mode 0600. Its `argv`
is the single Bash array assembled for the ordinary engine invocation.
`argv[0]` is the absolute path of `pineforge-run`, so phase 2 looks up no
program through `PATH`. A path that is relative, or a manifest publication failure,
returns status 4 with `harness_internal_error`. Other phase-1 failures retain their
ordinary statuses: missing input or C++ attestation or allowlist refusal 2,
copying, compilation or binding 3, compile-guard refusal 4, translation 5.

The caller must execute **every element of the manifest's `argv`, in order**,
without shell splitting, adding flags or reconstructing the command.
The following table describes how the entrypoint constructs it; the manifest
is authoritative.

| Arguments | Source and inclusion rule |
| --- | --- |
| Program | `${PINEFORGE_PREFIX:-/opt/pineforge}/bin/pineforge-run` |
| `--so`, `--ohlcv` | Built library, then the input directory's `ohlcv.csv` |
| `--inputs`, `--overrides` | `PINEFORGE_INPUTS`, `PINEFORGE_OVERRIDES`; always passed, empty when unset |
| `--input-tf`, `--script-tf`, `--bar-magnifier` | Corresponding `PINEFORGE_INPUT_TF`, `PINEFORGE_SCRIPT_TF`, `PINEFORGE_BAR_MAGNIFIER`; always passed, empty when unset |
| `--magnifier-samples`, `--magnifier-dist` | `PINEFORGE_MAGNIFIER_SAMPLES` and `PINEFORGE_MAGNIFIER_DIST`; unset or empty uses `4` and `endpoints` |
| `--generated-cpp`, `--transpiled` | The compiled source path and whether it was translated from Pine in this invocation |
| `--trade-start-ms`, `--chart-tz` | Nonempty `PINEFORGE_TRADE_START_MS`, `PINEFORGE_CHART_TZ`, in that order |
| `--magnifier-volume-weighted` | `PINEFORGE_MAGNIFIER_VOLUME_WEIGHTED` is `1`, `true`, `yes` or `on` |
| `--syminfo` | Nonempty `PINEFORGE_SYMINFO` |
| `--market-profile` | Nonempty `PINEFORGE_MARKET_PROFILE` |
| `--aux-security-feed`, `--aux-security-input-tf` | Nonempty `PINEFORGE_AUX_SECURITY_FEED`, `PINEFORGE_AUX_SECURITY_INPUT_TF`, in that order; both or neither |
| `--symbol-feeds` | Nonempty `PINEFORGE_SYMBOL_FEEDS` |
| `--max-symbol-feeds` | `PINEFORGE_MAX_SYMBOL_FEEDS` is set, including empty or `0` |
| `--max-inventory-bytes` | `PINEFORGE_MAX_INVENTORY_BYTES` is set, including empty or `0`. The flag is not forwarded on the compile-guard branch; the runner reads the setting from the inherited environment when the flag is absent |
| `--report-sink-fd`, `--run-id` | Corresponding `PINEFORGE_REPORT_SINK_FD`, `PINEFORGE_RUN_ID` is set; empty strings are retained |
| `--bench`, `--warmup`, `--repeats` | `PINEFORGE_BENCH` is `1`, `true`, `yes` or `on`; warmup/repeats use `PINEFORGE_WARMUP`/`PINEFORGE_REPEATS`, with unset or empty values defaulting to `3`/`20` |
| `--report-policy`, window arguments | Nonempty `PINEFORGE_REPORT_POLICY`, followed by each nonempty `PINEFORGE_WINDOW_START_MS`, `PINEFORGE_WINDOW_END_MS`, `PINEFORGE_PREROLL_BARS`, `PINEFORGE_FED_START_MS` as `--window-start-ms`, `--window-end-ms`, `--preroll-bars`, `--fed-start-ms` |
| `--request-feed-inventory` | The selected path produced a bound inventory |
| `--memory-plan` | Last, when `PINEFORGE_MEMORY_PLAN` is `1`, `true`, `yes` or `on`. Without an `ohlcv.csv` an empty `--ohlcv` follows |

A full run has one more, behind `--request-feed-inventory`: `--converter-warnings FILE`, if the
converter warned of something in `strategy.pine`. No manifest has it. These warnings stand on the
screen of phase 1, and the report of phase 2 has no `diagnostics.converter_warnings`.

Run phase 2 in the manifest's `cwd`, the entrypoint's working directory.
In particular, relative syminfo and symbol-feed index paths resolve there.
Preserve the phase-1 environment unchanged, as `inherits.environment` states.
The runner reads `PINEFORGE_LIMIT_TA_LOOKBACK`, `PINEFORGE_LIMIT_ARRAY_ELEMENTS`,
`PINEFORGE_LIMIT_MATRIX_ELEMENTS` and `PINEFORGE_LIMIT_MAP_PAIRS` from that environment, each as the
default of its flag (`--limit-ta-lookback` and so on). The engine also reads `PINEFORGE_RUN_JSON_PROFILE`,
`PINEFORGE_COMMAND_SCRATCH_MAX_BYTES`, `PINEFORGE_COMMAND_SCRATCH_DIR`,
`TMPDIR`, `PF_SCRATCH_ARENA_FD`, `PF_SCRATCH_ARENA_BYTES`,
`PF_SCRATCH_ARENA_JAILED`, `PF_SCRATCH_WINDOW_BYTES`,
`PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES`, `PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES`,
`PINEFORGE_WORK_FILE_LIMIT_BYTES`, `PINEFORGE_WORK_FILES`, `PINEFORGE_CLOSED_TRADES`,
`PINEFORGE_MEMORY_LIMIT_BYTES`, `PINEFORGE_MEMORY_RECORD`, `PATH` and locale settings. Build mode
exports or clears none of them, with one exception: when `PINEFORGE_WORK_FILES` is `memory`, the
entrypoint and the compiler use `/dev/shm` as their `TMPDIR`. Phase 2 needs no such change.

Preserve stdin and the inherited descriptors. Stdout carries the JSON report;
stderr carries diagnostics. If `PINEFORGE_REPORT_SINK_FD` is set,
`inherits.descriptors` records its value verbatim and `--report-sink-fd`
passes it to the engine. The caller opens that descriptor before phase 1 and
keeps the same descriptor open through phase 2. The engine validates it;
an empty value is forwarded for that validation. A launcher's outcome
descriptor belongs to the wrapper, must not alias the report sink, and is
neither opened nor selected by this contract.

The plain engine step is one process and can be the target of a launcher
that denies child-process creation. Its report-channel dispatch is excluded.
Build mode refuses **any set value, including empty**, for each of these
eleven names because their dispatch starts additional processes:
`PINEFORGE_REPORT_CHANNEL`, `PINEFORGE_TERMINAL_STATUS_FD`,
`PINEFORGE_REPORT_MAX_BYTES`, `PINEFORGE_DIAGNOSTIC_MAX_BYTES`,
`PINEFORGE_CHANNEL_WALL_MS`, `PINEFORGE_CHANNEL_STALL_MS`,
`PINEFORGE_CHANNEL_POST_EXIT_DRAIN_MS`, `PINEFORGE_CHANNEL_STOP_GRACE_MS`,
`PINEFORGE_REPORT_PLANNED_SINK_BYTES`, `PINEFORGE_REPORT_ATTEMPT_ID`,
`PINEFORGE_REPORT_HOST_ATTESTATION_FD`. The manifest records them in
`forbidden_environment_spawning`.

It also refuses `PINEFORGE_REPORT_PRODUCER`,
`PINEFORGE_REPORT_CANDIDATE_FD` and `PINEFORGE_REPORT_NATIVE_SINK_FD`,
recorded in `forbidden_environment_producer`. These three select or configure
the producer side of a channel, which has a different destination and
descriptor contract. Each refusal is status 4, `run_request_invalid`, option
`arguments`, naming the first offending variable. Ordinary full runs retain
their channel behavior.

No forbidden environment name may be introduced in phase 2. None of these
eleven `forbidden_flags` may be added to its argv:
`--report-channel`, `--terminal-status-fd`, `--report-max-bytes`,
`--diagnostic-max-bytes`, `--channel-wall-ms`, `--channel-stall-ms`,
`--post-exit-drain-ms`, `--stop-grace-ms`, `--planned-sink-bytes`,
`--attempt-id`, `--host-attestation-fd`.
Build mode checks every argv token, including option values, against these
flags, including the `--flag=value` form. A matching token is refused with
status 4, `run_request_invalid`, option `arguments`, naming that token;
the compiled library is removed and no manifest is published.
The plain `PINEFORGE_REPORT_SINK_FD` remains allowed.

The launcher observes the engine's own exit status. The engine step returns
0, 1 or 2, plus death by a signal: 0 means the report was written and the run
completed; 1 means a failed run, harness fault or report that could not be
written whole; 2 means argparse refused the command line or explicit request
validation failed. The module docstring of `docker/run_json.py` describes
failures and incomplete publication. The docstring of `main()` in the same
file documents the exit codes. `main()` returns `failure.exit_status` for a
`RunFailure`, or `typed.exit_status` for an error that `_typed_failure()`
recognizes.

The argument parser calls `self.exit()` with status 2 in `_ArgumentParser.error()`.
An out-of-range `--report-sink-fd` also sets `exit_status` to 2, in
`_validate_sink_options()`. The standalone `csv2bin` subcommand returns 2 on
`BarsError` or `RunFailure`, in `_csv2bin_main()`, but the
entrypoint never selects it.

If report-channel setup fails, `_host_main()` writes to `stderr` and returns 1.
Otherwise it returns the run's `status`. The process exits through
`sys.exit(_host_main())` in the `if __name__ == "__main__":` block at the end
of `docker/run_json.py`.

Statuses 3 (compile or bind failure) and 5 (transpile failure) are
build-phase-only; the engine step never returns them. Status 4 is only the
entrypoint's mapping, or a usage/limit failure of an opt-in compile guard or
of build-only (including a manifest publication failure). The entrypoint's
2 means missing input or a C++ attestation or allowlist refusal; the engine step's argparse
2 has a different meaning despite sharing the number.
The entrypoint maps **every nonzero engine status to 4**, with
`[pineforge] backtest failed` on stderr. The manifest's structured
`status_mapping` records `engine_step_statuses`, `engine_step_meaning`,
`build_phase_only`, `entrypoint_only_codes`, `full_run_mapping` and `signals`;
the mapping and its entrypoint code use the same `ENGINE_FAILURE_STATUS`
constant. A process terminated by a signal has no status of its own; the
caller reports it, conventionally as 128 plus the signal number.
A wrapper needing the entrypoint's mapping must apply it itself, after
interpreting its launcher's own outcomes and signals.

Phase 2 reads the library, CSV chart and generated source named in
`artifacts`, syminfo and symbol-feed indexes when requested, and the CSVs
those indexes name. It does not read a bound inventory. The manifest hashes
the library, compiled source and bound inventory as left by phase 1.
`artifacts.ohlcv.sha256` is null: the CSV mount is read during phase 2 and is
not hashed by the build. `artifacts.request_feed_inventory` is null when no
inventory was bound. Keep these inputs and the installation's interpreter,
modules and native dependencies readable until the engine exits.

The library, inventory files, manifest and compiled source persist in `work_dir`.
For mounted C++ this source is the private copy used for the allowlist and
compilation, including with `PINEFORGE_ALLOW_UNATTESTED_CPP=1`. The existing
inventory binder may also retain its temporary publication file.
Phase 2 must finish before the caller removes these files. Engine writes go
to stdout, the inherited report descriptor when selected, and temporary
report-sink, report-replay and command-store files under `TMPDIR` (otherwise
`/tmp`); `PINEFORGE_COMMAND_SCRATCH_DIR` can select a separate command-store
directory. With `PINEFORGE_WORK_FILES=memory` they lie in memory and need no directory.
The entrypoint passes no named report-output, replay-output or
spill-directory flags. Provide writable scratch and sink destinations
separately from the read-only build directory.

The wrapper has three mandatory duties at the trust boundary:

1. Terminate **every process started by phase 1 before reading anything
   from the work directory**, using its process containment mechanism.
   Waiting for the entrypoint alone is insufficient.
2. In addition to checking the artifact hashes, obtain and verify the
   manifest's own sha256 over a channel **only the wrapper owns**.
   Hashes stored inside the manifest do not establish its integrity.
3. Mount the work directory **read-only for phase 2**, and verify the
   artifact hashes before executing the manifest argv.

The entrypoint runs inside phase 1 and cannot establish those guarantees
for its caller.

### Opt-in compile guards

The entrypoint can apply cooperative limits to compilation on Linux. The
feature is off when all three settings are unset. Once any setting opts it in,
an unset dimension and a dimension set to `0` are both unlimited. With no
positive setting, the entrypoint keeps its original compiler and
inventory-binding commands, environment, output and exit statuses after
validating the supplied values.

| Environment setting | Unit and scope | Value resolution |
| --- | --- | --- |
| `PINEFORGE_COMPILE_WALL_MS` | Milliseconds from before compiler launch through all helpers and selected inventory binding | Unset or `0`: unlimited; positive: exact |
| `PINEFORGE_COMPILE_AS_BYTES` | Per-process address space, installed as inherited `RLIMIT_AS` with equal soft and hard limits before compiler or binder execution | Unset or `0`: unlimited; positive: exact |
| `PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES` | Combined raw stdout and stderr bytes from the compiler, its helpers and the binder | Unset or `0`: unlimited; positive: exact |

A set value must contain decimal digits only and fit `0..9007199254740990`.
An omitted setting is unlimited once the feature is opted in, and `0` is also
unlimited. A positive value is used exactly. A positive address-space request
above the inherited hard limit is refused before launch. Empty strings, signs,
whitespace, fractions and values outside the range are usage errors: one
`run_request_invalid` failure line with
`args: {"option":"arguments"}` on stdout and exit 4.

For example, these settings allow 30 seconds, 2 GiB of address space per
compiler process, and 64 KiB of compiler/binder diagnostics:

```bash
docker run --rm \
  -e PINEFORGE_COMPILE_WALL_MS=30000 \
  -e PINEFORGE_COMPILE_AS_BYTES=2147483648 \
  -e PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES=65536 \
  -v "$(pwd)/strategy.pine:/in/strategy.pine:ro" \
  -v "$(pwd)/ohlcv.csv:/in/ohlcv.csv:ro" \
  pineforge > report.json
```

The wall deadline is absolute and includes waiting for descendants after
the driver exits. Progress and binder launch do not renew it. On expiry,
the guard stops and reaps descendants, including detached orphans adopted
through Linux child-subreaper support, and returns exit 4 with
`run_deadline_exceeded` and `args: {"stage":"compile"}`. Cleanup has a
1,000 ms grace; the hosting layer must retain ownership if a task cannot
be reaped within it.

The diagnostic collector reads at most the byte cap plus one probe byte.
It forwards at most the cap to stderr, without decoding bytes or adding a
truncation marker. Observing the probe stops compilation and returns exit 4
with `diagnostic_budget_exceeded` and
`args: {"cap_bytes":B,"used_bytes":B,"requested_bytes":1}`. Exact fit followed
by EOF is allowed. Both compiler streams share one allowance, which is also
shared with the binder. Fixed entrypoint progress and failure messages are
separate from this compiler-output cap.

An ordinary compiler or binding failure still exits 3. Address-space
allocation failures also retain that status: the guard does not infer a
memory-limit cause from diagnostics, allocation errors or child signals.
The compiler flags, including `-ffp-contract=off` and whole-archive linking,
are unchanged.

A compile that stops because of a limit outside these three settings, such as
a file-size, open-file or process-count limit that the host applies, is not
typed either. The entrypoint decodes only the wait status of the compiler
driver it started, and any nonzero status that is not one of the typed stops
above is an ordinary compile failure, exit 3. Measured with the compiler of
the 1.10.0 image (g++ 14.2.0, Debian 13, arm64), the driver ended with exit 4
for a file-size limit (its own internal-error status: it reports the death of
its helper itself) and with exit 1 for an open-file, process-count or
address-space limit, the same status as a syntax error. None of them reached
the entrypoint as a signal. The status therefore names no cause, and the
entrypoint does not read the compiler's text for one. Telling such a stop
apart needs evidence from whoever enforces the limit, not the compiler's
status or output.

These controls are engine guards. They do not establish namespaces, cgroups,
RSS or aggregate memory quotas, cumulative tree CPU limits, temporary-storage
quotas, task quotas, or signed installation evidence. The host supplies those
controls and owns the outer process lifetime and report channels. These
settings apply to compilation and binding; transpilation and backtesting
have their own controls. A requested guard requires Linux procfs and
child-subreaper support; an unavailable mechanism is a usage refusal.

### Opt-in supervised report channel

`docker/pineforge_report_supervise.py` is an opt-in, separate-process report
channel (`--report-channel supervised/v1 --terminal-status-fd M ...`, or the
environment names listed in its module docstring). It is OFF by default: with
no channel option or variable set, `run_json.py` behaves exactly as before. It
is **not yet host-attested**: every invocation refuses with
`run_isolation_unavailable{reason:"policy"}` before starting a producer. What
follows holds once a host can attest its isolation; until then only the tests of
this repository run it. The full report needs an external sink descriptor; the
internal snapshot handoff is pending. It does not forward the host run-quota
marker, so it refuses to start when any variable whose name starts with
`PF_RUN_QUOTA_` is set.

Limits. Report, diagnostic, wall and stall limits are unlimited when unset or
`0`; a positive value is exact and a positive host grant can only constrain it
(a request above the grant is refused, never clamped). Two cleanup graces have a
default: `--post-exit-drain-ms` (how long diagnostic and receipt pipes may stay
open after their owners exit) and `--stop-grace-ms` (the wait between the
terminate request and the forced kill), both 1000 ms by default and unlimited
at `0`. A value of `0` for `--stop-grace-ms` disables the forced kill, so the
supervisor then waits for the producer's process group to exit. The same
unsigned-decimal grammar applies to every limit.

Terminal record. Each handled outcome produces one `pf-run-terminal/v1` record
with the members `schema`, `version`, `contract`, `attempt_id`, `invocation`,
`complete`, `exit_class`, `failure`, `exit_status`, `diagnostics`, `producer`,
`limits`, `report_charged_bytes`, `channels`, `sink_verification`, `usage` and
`cleanup`. `diagnostics` is a list of text strings, each cut at 1,024 bytes;
refusals and expired graces name their parameter there. Each entry of `limits`
(including `post_exit_drain_ms` and `stop_grace_ms`) reports `requested`,
`granted` and `effective`, with `effective` null for an unlimited dimension.
`complete` stays false while the native execution domain is not measured empty.

Sink validation. Unjailed runs validate the native sink in file mode with an
optional cap. Under the jailed profile the validator runs in provisional stdout
mode with a positive bound: `--planned-sink-bytes`
(`PINEFORGE_REPORT_PLANNED_SINK_BYTES`) or the positive report allowance, and the
run is refused before launch when neither exists. The supervisor holds up to
that bound in memory until the validator exits 0 with a complete receipt, so an
operator who sets a very large report allowance on a jailed profile lets the
supervisor grow to that size. `--container-memory-limit` holds it to a share, `report_channel_limit` of the plan.
A result file (`--report-sink-format 2`) is
validated in the same way. It has the report in it, so whoever sets
`--planned-sink-bytes` counts the whole file; in the text form the report was
never part of the sink.

### Transpile only (Pine → C++, no backtest)

Set `PINEFORGE_TRANSPILE_ONLY=1` to emit the generated C++ on stdout and exit
— no OHLCV needed:

```bash
docker run --rm -e PINEFORGE_TRANSPILE_ONLY=1 \
  -v $(pwd)/strategy.pine:/in/strategy.pine:ro \
  pineforge > strategy.cpp
```

What the converter warns of goes to the screen (stderr), so the file has the C++ alone.

Optional env vars apply parameter overrides before the backtest runs:

| Env var                | Maps to                       | Example                                                  |
| ---------------------- | ----------------------------- | -------------------------------------------------------- |
| `PINEFORGE_INPUTS`     | `strategy_set_input(k, v)`    | `'{"Fast Length": "8", "Slow Length": "21"}'`            |
| `PINEFORGE_OVERRIDES`  | `strategy_set_override(k, v)` | `'{"default_qty_value": "5", "commission_value": "0.04"}'` |

`PINEFORGE_INPUTS` / `PINEFORGE_OVERRIDES` are JSON objects of
`{string: string}` (quote numeric values too; the runtime parses on its side).
A JSON number is still accepted and passed as Python spells it (`5` as `"5"`,
`1e3` as `"1000.0"`); a boolean, `null`, an array or an object is refused before
the run (`run_request_invalid`), so spell a boolean `"true"` / `"false"`.
Empty / unset → defaults from the original `strategy(...)` and `input.*()` calls.

### `PINEFORGE_OVERRIDES` keys

Each key maps to a single argument of the Pine `strategy(...)` call
and may be set independently. The runtime applies only the keys you
provide; everything else stays at the strategy's compiled-in default.

| Key                       | Type                 | Allowed values / range                                              | Notes                                                           |
| ------------------------- | -------------------- | ------------------------------------------------------------------- | --------------------------------------------------------------- |
| `initial_capital`         | number               | `> 0`                                                               | Starting equity in account currency.                            |
| `pyramiding`              | integer              | `>= 0`                                                              | Max same-direction entries before further entries are blocked.  |
| `slippage`                | integer              | `>= 0`                                                              | Per-fill slippage in ticks (mintick units).                     |
| `commission_value`        | number               | `>= 0`                                                              | Commission magnitude. Units depend on `commission_type`.        |
| `commission_type`         | enum                 | `percent`, `cash_per_order`, `cash_per_contract`                    | Selects how `commission_value` is interpreted.                  |
| `default_qty_value`       | number               | `>= 0` (the checked settings API refuses a negative value)          | Default order size, interpreted per `default_qty_type`.         |
| `default_qty_type`        | enum                 | `fixed`, `percent_of_equity`, `cash`                                | Default sizing mode for `strategy.entry/order` calls.           |
| `process_orders_on_close` | boolean              | `true` / `false` (or `1` / `0`)                                     | When true, market orders fill at bar close instead of next open.|
| `close_entries_rule`      | enum                 | `ANY`, `FIFO`                                                       | How `strategy.close(id)` selects entries (FIFO is the default). |

Example combining several keys:

```bash
docker run --rm \
  -v $(pwd)/strategy.cpp:/in/strategy.cpp:ro -e PINEFORGE_ALLOW_UNATTESTED_CPP=1 \
  -v $(pwd)/ohlcv.csv:/in/ohlcv.csv:ro \
  -e 'PINEFORGE_OVERRIDES={
        "initial_capital":"100000",
        "default_qty_type":"percent_of_equity",
        "default_qty_value":"10",
        "commission_type":"percent",
        "commission_value":"0.04",
        "slippage":"2",
        "pyramiding":"0",
        "process_orders_on_close":"true",
        "close_entries_rule":"ANY"
      }' \
  pineforge | jq '.applied_overrides'
```

Runtime args (passed to `run_backtest_full` rather than the strategy
header) are configured via separate env vars:

| Env var                       | Default        | Notes                                                                 |
| ----------------------------- | -------------- | --------------------------------------------------------------------- |
| `PINEFORGE_INPUT_TF`          | auto-detect    | Chart bar timeframe: `'1'`, `'5'`, `'15'`, `'60'`, `'D'`, `'W'`, ...  |
| `PINEFORGE_SCRIPT_TF`         | = input_tf     | Strategy timeframe; **must be ≥ input_tf** (engine throws otherwise)  |
| `PINEFORGE_BAR_MAGNIFIER`     | as declared    | `true` enables intra-bar OHLC path sampling for stop/limit fills, `false` turns it off. Unset or empty follows the script's `use_bar_magnifier` declaration; without one it is off. In the report, `applied_runtime` and `diagnostics` show what the run used |
| `PINEFORGE_MAGNIFIER_SAMPLES` | `4`            | Sub-bar sample count when magnifier is on (≥2)                        |
| `PINEFORGE_MAGNIFIER_DIST`    | `endpoints`    | `uniform`, `cosine`, `triangle`, `endpoints`, `front_loaded`, `back_loaded` |
| `PINEFORGE_REPORT_SINK_FD`    | unset          | Raw `--report-sink-fd` value; set-empty is forwarded                    |
| `PINEFORGE_RUN_ID`            | `""`           | Raw `--run-id` for the sink header; set-empty is forwarded as empty (a caller that needs an id refuses empty itself); unset keeps the empty default |

The caller must open an inheritable descriptor numbered from 3 through INT_MAX, excluding 5 and any phase descriptor; `run_json.py` closes its copy after capture.
An invalid value is refused like `--report-sink-fd` (entrypoint exit 4), and the failure line or small success document stays on stdout.

### Instrument metadata (`PINEFORGE_SYMINFO`)

`PINEFORGE_SYMINFO` (the harness's `--syminfo`) names a JSON file holding the
instrument's metadata, either a flat object or `{"syminfo": {...}}`. A full
instrument record can be passed as it is: every text and every number in it is a
field of the chart's market, `type`, `currency` and `volumetype` as much as
`sector` or `employees`. A script reads each by its name, and the engine works
with those it knows. The harness prepares
the setter arguments before applying them. The fields with a rule of their own are lot
metadata, `series_origin_ms`, `mintick`, `variable_tick_size`, `pointvalue`,
`timezone`, `session`, `session_kind`, `regular_hours`, `extended_hours`,
`session_holidays`, `session_corrections`, `currency_rates`, `country`, `tickerid`,
`pro_name`, `closing_prints` and `trades_at_zero`; under any other name `null`, `true`, `false`, an
empty text, a list and an object set nothing.

`PINEFORGE_MARKET_PROFILE` (the harness's `--market-profile`) names a market profile of the
image. It has the hours, the price step and the other facts of a kind of market, for all that
your own file leaves open. The file counts first, name by name:
[The facts of a market](../docs/pages/configuration.md#the-facts-of-a-market-market_facts). Where the profile has no
days off, the report says so: name them in your file, in `session_holidays`.
`docker run --rm --entrypoint /opt/pineforge/bin/pineforge-run IMAGE --list-market-profiles`
prints the names.

On the chart `session` gives the local trading hours. Hours without days mean Monday to Friday; a market that trades at the weekend names its days, `1700-1600:1234567`, or uses `24x7`.
Write a night in one piece and in front of its day, `1500-0500,0845-1345`. A table by the day of
the calendar cuts it at midnight, `0000-0500,0845-1345,1500-0000`, and gives the run other days:
it warns of that (`session_cut_at_midnight`) and names the line to write.
`session_kind` sets `syminfo.session` to `regular` (default) or `extended`
through `strategy_set_syminfo_string`.

`type` is the kind of market, the word that a script reads in `syminfo.type`. Every
market of a crypto exchange, spot, perpetual or index, is `"crypto"`. A commodity that
is traded as a CFD is `"cfd"`. Everything else is written as its own kind: `"stock"`,
`"fund"`, `"dr"` (a depositary receipt), `"futures"`, `"forex"` or `"index"`. So
`syminfo.type == "crypto"` is true for a perpetual contract, too. Without `type` a
script reads `"crypto"`.

`tickerid` is the symbol with its exchange, for example `"EXCHANGE:TICKER"`. A script
reads it in `syminfo.tickerid`, what stands before the first colon in `syminfo.prefix`
and what stands behind it in `syminfo.ticker`. A `ticker` in the file counts over
that. Without either a script reads `"UNKNOWN"` in `syminfo.ticker`.

`trades_at_zero`, `true` or `false`, says whether this market can trade at 0 or below, as a
spread can. Some price files write a time without a trade as a row of noughts. So without
`true` the run refuses the chart's file, and that of the exchange's own days (`own_feeds`), at
their first price of 0 and names its line. Another symbol's file is read as it is:
`diagnostics.notes` says how many such rows it has and where the first one stands, unless the
word stands in that symbol's `syminfo`. A file with a price below 0 needs no such word.

`session_holidays` lists the symbol's days off and `session_corrections` its days
with other hours. For a US share over November and December 2025:

```json
{"type": "stock", "mintick": 0.01, "timezone": "America/New_York", "session": "0930-1600",
 "session_holidays": [20251127, 20251225],
 "session_corrections": [[20251128, "0930-1300"], [20251224, "0930-1300"]]}
```

A date in `session_holidays` names the trading day whose last part ends on it. With a night and
a day session that is the date of the day session, whichever of them the hours write first:
`1500-0500,0845-1345` or `0845-1345,1500-0500`. Up to 2.0.2 the second form needed the next
date, and Monday's for a Friday. The warning `dates_named_by_day_session` says so once.

The word `DAYOFF` in the place of a date's hours, such as `[20250109, "DAYOFF"]`, makes it a day
off, too. Give both lists for all of the run, also with the days off of the same year ahead of its
first bar, such as 1 January, or neither. Without a list a day ends with its last bar; on the types
`"crypto"`, `"forex"` and `"cfd"`, and in hours without a close between two days, such as
`1700-1700`, a day that stops early shows its daily value with the first bar of the next trading day instead.
A list is a timetable: the days that it names end at their own
time, and all others at the usual one. A short day that the list leaves out
shows its daily value with the first bar of the next trading day, and no longer
with its own last bar. The warning `request_ended_next_day` counts the days whose
value came that late.

`variable_tick_size` is for a market whose price step grows with the price, such
as Korean and Taiwanese shares. It takes TradingView's table as one text: a step,
the price up to which it applies, the next step, and so on, and last the step
above the highest of these prices, for example
`"0.01 10 0.05 50 0.1 100 0.5 500 1 2500 5"`. It counts for a C++ program. A
script has one step at every price, as on TradingView, where `syminfo.mintick` is
today's: name that one as `mintick` beside the table, or the script counts in
steps of 0.01.

`scripts/run_strategy.py --runner docker` sends the remaining by-name numeric
settings in a separate `syminfo_metadata` object. For example:

```json
{"qty_step":0.25,"_pineforge_runner_syminfo":{"strings":{"currency":"USD"}},"syminfo_metadata":{"account_currency_fx":1.25,"series_origin_ms":1704067200000}}
```

The image passes each convertible value to `strategy_set_syminfo_metadata`
in object order, like ctypes. The example supplies a scalar FX rate, then
declares an origin. The same transport works
for fundamental fields and indexed calendar days. An omitted object adds no
settings, nor does a null in it; zero is a setting. A value that is no number sets nothing
there either, such as a list of days off. Nor do `mintick`, `pointvalue`, `qty_step` and
`mincontract`, which belong in the record itself. The screen (stderr) and
`/diagnostics/syminfo_metadata_ignored` name them.
A setting of an earlier version that is no longer one stops the run with
`setting_rejected`, `reason` `removed`; the message says what to give instead.
`pricescale` and `minmove` can stand here or in the record itself. A script reads them as
`syminfo.pricescale` and `syminfo.minmove`, and the engine takes its price
steps from them. Leave them out and a script reads `na`; the converter then
notes each read with `PF-W1520`.
The runner puts its type and its other texts inside
`_pineforge_runner_syminfo` (`type` and `strings`, respectively), the only place
where an older image reads them. They count over the same fields of the record.
They use `strategy_set_syminfo_type` and `strategy_set_syminfo_string`.
The current reader acknowledges this object with `runner-syminfo/v1`.
Libraries without these optional exports continue without those fields and
print one stderr warning naming the skipped keys. If that acknowledgment is
absent, the host treats the image reader as too old and prints one warning
naming the forwarded keys; this is how the host detects a reader that
predates the marker. `scripts/run_strategy.py --strict-metadata` refuses
missing optional exports or an old reader, naming the keys and pointing to
`--runner ctypes`; the default remains warn and run. Earlier published image
readers ignore the new objects; use an image built with the matching harness
for both runners to agree.

- `qty_step` declares the quantity grid, so order quantities are floored to
  that step. `mincontract` is the instrument's lot size (TradingView's
  `syminfo.mincontract`) and is also supplied as its own metadata key, so a
  script's `syminfo.mincontract` reads retain the declared minimum.
- An explicit `qty_step` takes precedence over `mincontract`, regardless of
  JSON member order. When both are declared, the grid uses the explicit step
  while minimum readback keeps its own value. With `qty_step` absent or
  `null`, a valid `mincontract` continues to supply both the grid and the
  minimum metadata; minimum-only behavior is unchanged.
- An absent or `null` key is ignored. If both quantity keys are absent or
  `null`, no quantity metadata is applied and the run remains gridless.
- Both keys require positive finite JSON numbers. Any other non-null value
  (`0`, `-1`, `"0.001"`, `true`, `false`, `NaN`, `Infinity`, `-Infinity`, a list
  or an object) fails the run before any setter runs. The failure line on
  stdout uses code `lot_grid_rejected`; its message is
  `syminfo.<key> must be a positive finite number, got <value>`, where `<key>`
  is `qty_step` or `mincontract` and `<value>` is the parsed value re-encoded
  as JSON (so `1e-400` shows as `0.0`) cut to 80 characters (`got true`,
  `got "0.001"`). The harness exits with status 1 and the entrypoint with
  status 4. A strategy library without `strategy_set_syminfo_metadata`
  refuses a quantity value that would be applied, with code
  `strategy_library_incompatible`: the harness never runs without the grid
  it was given. An unreadable file, invalid JSON or a document without a JSON
  object is refused with `syminfo_unreadable` and `args.reason` `io`,
  `not_json` or `not_object`. A recognized non-quantity value that cannot be
  converted uses `syminfo_unreadable` with reason `value_type`, also before
  any setter runs (see "The failure line" below).
- An applied grid is recorded as `applied_runtime.syminfo`. A `qty_step`-only
  document records `{"qty_step": <step>}` without a `mincontract` member.
  When a minimum is declared, the record is
  `{"qty_step": <effective_step>, "mincontract": <minimum>}`; the two values
  can differ. The same metadata is recorded in
  `fingerprint.provenance.runtime`: its fingerprint digest differs from the
  gridless run's. Without any recorded metadata the key is absent
  and the report, fingerprint included, is what it was before these keys were
  supported, apart from
  `elapsed_seconds` (and, with `--bench`, the timing samples). `mintick`,
  `pointvalue`, `timezone` and `session` are not recorded. Every other text and
  number of the record is, under its own name.
  Raw metadata calls are recorded under `applied_runtime.syminfo.syminfo_metadata`
  as `[name, value]` pairs so that the fingerprint retains their order. Nonfinite
  doubles are recorded as `"nan"`, `"inf"` or `"-inf"`.
- Without a `mintick` (or `pricescale` with `minmove`) a script counts prices in steps of 0.01, and so do its
  `loss=`, `profit=`, `slippage` and `syminfo.mintick`. The run says so once, on the screen (stderr) and as
  `price_step_not_given` among the warnings of the report, if the script gives a distance in steps or if the
  prices of the last 250 chart bars don't fit: more than a third of them lie between two steps, or all of them
  are multiples of a coarser step. It names the step that the prices show. Take it from your market's exchange,
  and if it is 0.01, name that.
- A step that you name has to be your market's own. With the 0.01 of a coin of a hundred dollars every
  fill of one of 0.02 dollars is at 0.02. If more than two thirds of these prices lie between two steps,
  the run says so once (`price_step_too_coarse`). A step twice as
  coarse isn't noticed: half of the prices lie on it. The prices of a share that are adjusted for splits
  or dividends lie between its steps as well. Then the step is right, and you can leave it.

- `series_origin_ms` declares the open time in epoch
  milliseconds of the **first bar of the series the reference ran on**,
  which may differ from the feed start or the report window. It must be a
  positive JSON integer; `0`, negative values, floats, strings, booleans,
  `NaN` and `Infinity` fail with `syminfo_unreadable`, `args.reason`
  `value_type`, and a message naming `series_origin_ms`. Absent or `null`
  applies nothing: existing behaviour, report and fingerprint are unchanged.
  A library without `strategy_set_syminfo_metadata` fails with
  `strategy_library_incompatible`, as for `mincontract`.
- Declaring this origin also dates the requested series: every
  `request.security` series starts at midnight UTC of the origin's date,
  unless `security_range_start_ms` names another start. Without a
  declaration it starts at midnight UTC of the first loaded chart bar's date,
  and a weekly or monthly bar counts from the first day of its period. A plain
  security expression stays `na` until the first completed higher-timeframe
  bar, and an EMA inside a `request.security` expression is `na` for its first
  `length - 1` inputs and then SMA-seeded, whether or not an origin is declared.
- The chart EMA warmup needs no declaration. With no metadata at all a chart
  `ta.ema`, and the EMAs embedded in `ta.macd`, `ta.kc` and `ta.tsi`, follow
  TradingView's rule: `na` until `length` inputs exist, then their simple
  average, then the recursion. An input that is `na` is no input: that bar
  answers `na`, the state is kept and the next input continues from it. The
  rule holds wherever the script computes a chart EMA: in the per-bar
  callback, and in the cache a generated strategy fills for its
  constant-length top-level calls before the first bar of a batch run with
  no named timeframe, no bar magnifier and no stream. Both give the same
  series. It depends neither on `series_origin_ms` nor on the
  `request.security` warmup, and no setting turns it off: a bar whose EMA
  must have a value needs `length - 1` bars of the feed before it.
- The raw key `security_range_start_ms` in `syminfo_metadata` starts the
  requested series elsewhere than on the origin's date, for example with the
  first loaded bar when the feed also holds bars from before the origin.
  `scripts/run_strategy.py`, the corpus driver, declares the first computed
  bar that a TradingView export records (`rangeProvenance.returnedRange.from`
  or `range.returned.from` in its `metrics.json`) as `series_origin_ms`. When
  the loaded chart feed starts on that bar, it writes no
  `security_range_start_ms`, so the requested series start on the origin's
  date, as for any caller that declares its origin. When the feed starts
  elsewhere, it gives the time of the chart's first loaded bar, also when a
  magnified run reads finer bars that begin later. A probe's own
  `security_range_start_ms` or `series_origin_ms` wins, and the loaded feed
  is left as it is.
- A flat origin declaration echoes `{"series_origin_ms": <v>}` in
  `applied_runtime.syminfo` and `fingerprint.provenance.runtime`. Once the
  first fed chart bar is known, it also carries `series_origin_first_bar_ms`
  and `series_origin_offset_ms` (first bar minus origin). Origins equal to
  or earlier than the first fed bar are accepted, including fractional-bar
  offsets. A later origin is also accepted and adds the typed warning
  field `"series_origin_warning": "origin_after_first_bar"`.
  A wrong declared origin gives wrong values; the declaration does not
  recover missing history. A live run reads it the same way
  (`--syminfo series_origin_ms=<v>`): the script starts with the first bar that
  opens at or after it.
- `currency_rates` lists the rates between two currencies: for an account in
  another currency than the symbol's, and for the script's own conversions.
  Without a rate such an account counts 1 to 1, and the run warns of it
  (`account_currency_rate_missing`).
  [Its form, and which rate counts when](../docs/pages/configuration.md#rates-between-any-two-currencies).
  Each pair goes to `strategy_set_currency_rate_series`, and
  `applied_runtime.syminfo.currency_rates` records its `from` and `to`, the number
  of `points` and `effective_values_sha256`, the hash of its times and rates.
  A list of another form, and a pair that the engine refuses (one currency twice,
  times that don't rise, a rate that isn't above 0), fail with `syminfo_unreadable`,
  `args.reason` `value_type`; a library without the function fails with
  `strategy_library_incompatible`. Absent, `null` or empty applies nothing.

`docker/run_json.py` is vendored: pineforge-release copies it from the engine tag
at every release, so the metadata handling (`mincontract`, `series_origin_ms`)
lives in this file.

### Matching a TradingView backtest range

Without `series_origin_ms`, a run calculates from the first bar in the feed.
If the feed starts before TradingView's first computed bar, those extra bars
warm up indicators on history TradingView did not use. If TradingView starts
calculating at the first bar of your range, start your feed at that bar and set
`series_origin_ms` to its open time in epoch milliseconds. Declaring the
start does not trim the feed. If TradingView uses earlier bars, include that
history in the feed and leave `series_origin_ms` unset.

TradingView has bars from before the chart's first one, also for the script's
requests. A run has only those that you hand in, so a 200-day average on a chart
of minutes is `na` until 200 days have passed. From 2.0.0 on you can hand in a file
from further back for each timeframe that the script requests on the chart's symbol,
in `symbols/symbols.json`:

```json
{"symbols": {}, "own_feeds": {"1D": "chart-1D.csv", "1W": "chart-1W.csv"}}
```

and name the first day of these files in `syminfo.json`, here 1 January 2020:

```json
{"type": "crypto", "mintick": 0.01, "timezone": "Etc/UTC", "session": "24x7",
 "syminfo_metadata": {"security_range_start_ms": 1577836800000}}
```

```bash
docker run --rm \
  -v $(pwd)/strategy.pine:/in/strategy.pine:ro \
  -v $(pwd)/chart-15.csv:/in/ohlcv.csv:ro \
  -v $(pwd)/symbols:/in/symbols:ro \
  -v $(pwd)/syminfo.json:/in/syminfo.json:ro \
  -e PINEFORGE_SYMBOL_FEEDS=/in/symbols/symbols.json \
  -e PINEFORGE_SYMINFO=/in/syminfo.json \
  pineforge > report.json
```

Without `security_range_start_ms` the requests start with the chart's first day,
whatever the files hold. Days from before the chart make no weeks or months: give
those a file of their own. With this setting a feed of finer bars (below) brings the
history of every longer timeframe, too. The other way, in older versions as well, is a
longer chart: hand in its bars from further back, and say with
`PINEFORGE_TRADE_START_MS` where trading begins. The earlier bars calculate and place
no orders.

Give a run no more history than TradingView had. A function such as `ta.highest`
that a bar can skip, behind `and` or in an `if`, remembers the bars that reached it,
so more history can change later trades, too.

TradingView includes the bar that opens at the end time of a backtest range.
For example, on a continuous 15-minute chart, an end time of 00:00 UTC includes
the 00:00 bar. Include that bar in the feed to match TradingView trade for
trade. If the feed stops before the end time, a market order placed on the
previous bar for the next open cannot fill. If it was an order to close a
position, that position stays open.

### Auxiliary bars for the chart symbol (`PINEFORGE_AUX_SECURITY_FEED`)

For `request.security` on the chart symbol, supply an OHLCV CSV with the
same columns as `ohlcv.csv` and the timeframe of its bars. The release helper
copies `aux_security_ohlcv_csv` to `/in/aux_security.csv` and sets
`PINEFORGE_AUX_SECURITY_FEED=/in/aux_security.csv` and
`PINEFORGE_AUX_SECURITY_INPUT_TF=<tf>` from `aux_security_input_tf`.
The entrypoint passes `--aux-security-feed /in/aux_security.csv` and
`--aux-security-input-tf <tf>` together. A missing partner exits with status 2.

Before the backtest the runner lends these bars to the engine with
`strategy_set_aux_security_feed_borrowed_v1(state, bars, n, input_tf)`. A strategy
library without that function gets a copy through `strategy_set_aux_security_feed`.
The host keeps auxiliary history before the chart
start and excludes rows at or after the request cutoff, when set. Use
`--symbol-feeds` separately for requests on other symbols.

### Other symbols' bars (`PINEFORGE_SYMBOL_FEEDS`)

A script that calls `request.security` on another symbol reads that symbol's
own bars, never the chart's. Without them, or when the index below lacks the
requested symbol string or timeframe, the run stops where the request's value
is read (`request.security(...) at line N: no data is pinned for this request,
and its value was read`, exit 4). `PINEFORGE_SYMBOL_FEEDS` (the
harness's `--symbol-feeds`) names a JSON index of those bars, installed through
the library's `strategy_set_symbol_facts` and `strategy_set_symbol_feed` (engine
1.0.0 and later):

```json
{"symbols": {
  "BINANCE:ETHUSDT": {
    "syminfo": {"tickerid": "BINANCE:ETHUSDT", "type": "crypto", "currency": "USDT",
                "mintick": 0.01, "pointvalue": 1.0, "session": "24x7", "timezone": "UTC"},
    "feeds": {"240": "ethusdt-240.csv", "1D": "ethusdt-1D.csv"}}}}
```

```bash
docker run --rm \
  -v $(pwd)/strategy.pine:/in/strategy.pine:ro \
  -v $(pwd)/btcusdt-240.csv:/in/ohlcv.csv:ro \
  -v $(pwd)/symbols:/in/symbols:ro \
  -e PINEFORGE_SYMBOL_FEEDS=/in/symbols/symbols.json \
  pineforge > report.json
```

- A symbol key is the string the script passes at run time, exchange prefix and
  suffix included, in any letter case: `BINANCE:ETHUSDT`, `ETHUSDT` and
  `BINANCE:ETHUSDT.P` are three symbols. For `input.symbol` it is the input's
  value (its default, or the `PINEFORGE_INPUTS` override). A string naming the
  chart's own market reads the chart when the chart's syminfo sets `tickerid` and
  that id is its ticker's `pro_name` listing (its `pro_name` is the same id); otherwise it is another symbol.
- One feed per timeframe the script requests, keyed in the engine's spelling:
  whole minutes as a bare integer (`"240"`, never `"4h"`), else `<n>D|W|M|S`;
  a bare `D`/`W`/`M`/`S` is folded to `1D`/`1W`/`1M`/`1S`. A request at
  `timeframe.period` (or `""`) reads the feed at the chart's timeframe.
- A feed is a CSV like `ohlcv.csv` (`timestamp,open,high,low,close,volume`, or TradingView's file; an
  empty volume is a symbol that publishes none), paths relative to the index.
  Each bar's close is its open plus the timeframe (calendar months for `M`),
  right for a 24x7 symbol; give a session-bound symbol a `time_close` column
  (unix ms; an empty cell falls back to open plus timeframe). Without one a day
  that is stamped when its `session` opens ends with these hours, and a short day
  of `session_corrections` with its own. Its other bars can show too late, and
  one line on standard error names each such file. Bars before the
  chart's first bar are delivered as history on it, from the start of the
  requests on (midnight UTC of the chart's first date, or
  `security_range_start_ms`); bars after its last are
  never read. A header-only feed installs the symbol without bars: its requests
  read na on every bar (a symbol with no bars in the window). If a symbol doesn't exist,
  give it such a feed, too.
- `syminfo` is the symbol's catalog object, flat or `{"syminfo": {...}}`. As for the
  chart, every text and every number in it, and in a `syminfo_metadata` object inside it, is a
  fact of the symbol, which `syminfo.*` reads inside the request; `tickerid` is set
  as its `canonical` fact, which no `syminfo.*` reads, and the optional `pro_name` as its `pro_name` fact: a key whose `pro_name` is itself is the listing a request of its bare ticker reads, and an entry without `pro_name` installs no such fact, as before (the chart's own `tickerid` and `pro_name` go to the engine too).
  Inside the request `syminfo.tickerid` is always the key and `syminfo.ticker`
  the record's `ticker`, or without one what stands behind the first `:` of its
  symbol. `mintick` and `pointvalue` take positive finite numbers. Every number
  reads NaN if omitted, even if the chart has a value.
  Missing string facts read empty.
- As for the chart, `"session": "1700-1600"` gives the symbol's local hours, `24x7` for all day, and
  `"session_kind": "regular"` or `"extended"` their kind. Any other text in either fails the run.
  Without hours the symbol's day starts at local midnight, and a request of minutes or hours that
  reads `session.ismarket` or another `session` flag fails the run: code `symbol_metadata_rejected`.
- Merge rule (TradingView's): with `lookahead` off a chart bar reads the latest
  requested bar whose close is at or before the chart bar's close; with it on,
  the latest that opened at or before the chart bar's open. A missing requested
  bar carries the last value forward (`gaps` off) or reads na (`gaps` on).
- Symbol and total feed counts default to no limit. `--max-symbol-feeds N`
  (`PINEFORGE_MAX_SYMBOL_FEEDS`) applies N to both counts; unset or `0` means
  unlimited. `--max-inventory-bytes N` (`PINEFORGE_MAX_INVENTORY_BYTES`) applies
  the same rule to inventory bytes in the binder; the runner reads none. Empty,
  negative and non-integer values are usage errors. `PINEFORGE_TV_COMPAT` is
  gone: the entrypoint refuses it (exit 2) and names
  [the settings in its place](../docs/pages/public-contract.md#options-that-200-removed-removed_options).
  The chart can be its own input or be cut from finer bars
  (`PINEFORGE_SCRIPT_TF` above the input timeframe): the merge goes by the chart
  bar's own times either way. The run
  is historical only. Each feed is a full pass of its request's expression over
  its bars. `request.security_lower_tf` on another symbol reads its feed too: the
  bars that close inside each chart bar.
- A feed must be at the timeframe it serves. Nothing aggregates another
  symbol's bars: the engine looks a feed up by the exact symbol string and
  timeframe, and `strategy_set_symbol_feed` installs the bars as given. A `240`
  feed does not serve a `D` request, and a `1` feed serves only a request at
  `1`, so give each requested timeframe its own bars.
- Series-length TA windows keep their full history by default. Set `PINEFORGE_LIMIT_TA_LOOKBACK` to cap
  them at N bars back; a length of N + 1 fits. TradingView's cap is 15,000.
- A script's arrays, matrices and maps end where TradingView's end. `PINEFORGE_LIMIT_ARRAY_ELEMENTS`,
  `PINEFORGE_LIMIT_MATRIX_ELEMENTS` and `PINEFORGE_LIMIT_MAP_PAIRS` set another end:
  [one table](../docs/pages/memory-management.md#where-a-list-a-matrix-and-a-map-end-memory_script_ends) has the three ends and settings.
- In all four, `0` means no limit; empty, negative and non-integer values are usage errors. The flag of
  `run_json.py`, such as `--limit-ta-lookback N`, takes precedence over its variable.
- An index or feed the harness cannot install (for example: not JSON, a bad
  timeframe spelling, two feeds at one timeframe, a CSV without `close`,
  timestamps that do not strictly increase, a bar of another symbol that closes
  after the next one opens, a non-positive `mintick`, exceeding a feed limit
  that was set, a library without the setters,
  a feed the engine refuses)
  fails the run before it starts: one line
  `{"engine":"pineforge","error":"--symbol-feeds: ...","code":"symbol_feeds_refused",...}`
  on stdout, harness exit 1, entrypoint exit 4 (see "The failure line" below).
  An invalid `pointvalue` reports `symbol_metadata_rejected` with field `point_value`.
- What was installed is recorded as `applied_runtime.symbol_feeds` (each
  symbol's facts, and per feed its bar count, first and last open and a hash of
  its values), so the fingerprint digest differs from a run without it. The
  `symbol_feeds` key is absent when the index names no other symbol.

For requests on the chart's own instrument, add `own_feeds` to the
`--symbol-feeds` index, for example
`{"symbols": {}, "own_feeds": {"1D": "chart-1D.csv", "1W": "chart-1W.csv"}}`.
`symbols` is required but may be empty. The same timeframe, CSV or `.bin`
file and total feed limit rules apply. When these bars close isn't asked, so a CSV
file needs no column `time_close`: a week behind a day off, or a month that begins on its
first trading day, may be shorter than its name says. But bars of another timeframe are
refused, such as hours under the name `1D`: they open much sooner behind each other than
that name says. (`run_json.py csv2bin --feed` writes closes, so for it such a CSV file still
needs the column.)

In a file of days, weeks or months, stamp each row at the time when its market opens: a week at
the opening of its first trading day. A file whose days, weeks or months are cut or stamped
elsewhere can be read a bar early or late. Name your days off (`session_holidays`), and a weekend
date that trades with its hours (`session_corrections`).

Version 2.0.2 refused a file of your own instrument if one of its bars closed behind the opening of
the next one. Without `time_close` a bar counts as long as its timeframe, so a week behind a day off
was enough. The run reads these files now and says so once for each (`file_refused_before`): most of
them are right, but one that is cut or dated by another clock than the market's, or stamped where
its bars end, looks the same. Compare a few bars with the chart. If they are right, a column
`time_close` with the time at which each of them closes ends the warning, and no value changes.

A daily file that a program has filled up with the days on which the market is closed is
refused, too. `resample("D").ffill()` in pandas makes such a file: its rows for Saturdays and
Sundays are the bar in front of them once more, or flat at its close. The run would take them
for trading days, so an average of twenty days would have them in it, and `W` could show the
week before on its last bar. It takes the same two days of the week in three of four weeks,
and without a `session` four weeks at least. One day off that has such a row stops nothing.
Leave out the rows of all days on which the market was closed.

If these rows have no volume and you gave no `session`, the run goes on and warns once
(`filled_rows_on_days_off`). An exchange that is open every day writes the same for days on
which nobody has traded, and then they are right: say `session`: `"24x7"`, and the warning is
gone. If the market was closed on these days, leave the rows out.

A completed period uses the matching
bar's open, high, low, close and volume. Weekly and monthly requests without
their own feed can use the supplied daily bars. Without a matching daily bar,
a completed day uses the aggregate of the chart's bars, which can differ from
the exchange's own daily bar. `applied_runtime.own_feeds` records the count,
first and last timestamps and values digest for each supplied timeframe.

### Selected-window contract revision

Engine 1.6.1 (released without a hub image) declares selected-window contract
revision `1.3-parity` through its `run_json.py --so <strategy.so>
--capabilities-json` probe: it
emits the four typed codes (`strategy_value_invalid`,
`engine_command_value_invalid`, `report_result_invalid` and
`report_post_execution_failed`), with value parity with the 1.4.0 reference on
tested cases, and no completeness claim (the published 1.6.0 image declares
`1.3`).

From 1.6.2, the engine/codegen image's `run_json.py --so
<strategy.so> --capabilities-json` probe declares revision `1.3`: with the
section-4 producers and manifest present and value ownership `complete`
(the completeness proof), it emits the four typed codes (`strategy_value_invalid`,
`engine_command_value_invalid`, `report_result_invalid` and
`report_post_execution_failed`). A build declaring `1.3` pairs only with a
`complete` receipt; `1.3-parity` remains the parity build's literal, and a
tuple holding both is invalid (the published 1.5.0 image declared
`1.3-parity`, earlier images carried no revision member; the published 1.6.0
image declared `1.3` without a completeness proof; and engine 1.6.1, released
without a hub image, declares `1.3-parity`).

| Capability member | Supported runtime | Unsupported runtime |
| --- | --- | --- |
| `selected_window_contract_revisions` | `["1.3"]` | `[]` |

This member belongs to the probe's `capabilities` object. The selected-window
wire version remains 1, the phase version 1 and the fingerprint/schema version 2.

### Recorded outputs (the harness's `--outputs`)

This section describes support released in **1.5.0**. Released
1.4.0 images do not provide recorded outputs.

A library compiled to record outputs keeps, besides its trades, values per bar,
values per run and events with an optional message (`docs/outputs.md` in the
engine repository). `run_json.py --outputs` turns recording on and writes the
record as the report's `outputs` key, just before `fingerprint`, with
`"outputs": true` in `applied_runtime`: the bars' times, each listed series,
the run constants, each horizontal level's price and every event (sequence,
output, bar, phase, value, message). Its keys are listed in the engine's
report-schema page. Without the flag the report is unchanged. On a library that
records no outputs the run fails before it starts: one line
`{"engine":"pineforge","error":"--outputs: this library records no outputs (compile the script as an indicator, or with outputs on)","code":"outputs_rejected","args":{"reason":"not_declared"}}`
on stdout, harness exit 1. With `--bench` the timed runs record too.

Recording preserves the typed provenance rules described below. The runtime
fact `"outputs": true` remains a boolean in both `applied_runtime` and the
fingerprinted provenance; input and override normalization runs before the
fingerprint is built. Recording does not certify a foreign source or replace
the native settings receipt. Without `--outputs`, no output API is called and
no `"outputs": false` runtime field is added. A provenance normalization
failure keeps the existing `fingerprint: null` behavior, including a recorded
output block when recording succeeded; an invalid output manifest instead
produces the structured failure line and no partial report.

The engine catches run errors (TF mismatch, an unsupported request,
unknown-input-TF, etc.) into `strategy_get_last_error()` and, with the
1.4.0 runtime, its code/args getters. The failure line below describes both
the coded form and the earlier text-only form. The container exits `4`
(the harness returns 1; the entrypoint maps any harness failure to 4).

### The failure line

Every failure of `docker/run_json.py` prints exactly one line on stdout and no
report, whatever failed: the run, the request, a file, the strategy library or
the harness itself. The one exception is a report stdout cannot take whole (a
closed pipe, a full disk): exit status 1, the reason on stderr, and no line
after the part written.

```json
{"engine":"pineforge","error":"<English text>","code":"<code>","args":{...}}
```

- `engine` and `error` lead, so the line starts with
  `{"engine":"pineforge","error":"` as before; `error` is the English text,
  unchanged wherever a text existed before codes.
- `code` is a stable code from the closed vocabulary `docker/run_failure_codes.json`
  (schema `pineforge-run-failure-catalog/v1`: each code's class, retryable flag,
  arguments and English templates). `args` holds its typed arguments: strings,
  integers, numbers. A code is never read from a text: a script's
  `runtime.error("<any text>")` is always `strategy_runtime_error`.
- The run's own failure takes its code from `strategy_get_last_error_code` and its
  arguments from `strategy_get_last_error_args` (re-parsed; anything but a JSON
  object of scalars becomes `{}`). A strategy library without the code getter
  (built before it) prints no `code` and no `args`: a run error with a text is
  the earlier `{"engine":"pineforge","error":"<text>"}` line, byte for byte, and
  a run status of 1 without a text is that line with the text `the run did not
  complete and the engine reported no error`.
- A run fails when the engine reports a text, a code, or a run status of 1
  (`strategy_last_run_status`). `runtime.error()` with an empty message therefore
  fails (`"error":""`, code `strategy_runtime_error`) instead of reporting the
  bars it reached as a result. With the code getter, a status of 1 with neither a
  text nor a code is `engine_unclassified_error`, text `the run did not complete
  and the engine reported no error`.
- Caps keep the line inside the first 64 KiB a reader takes: `error` is cut at
  16 KiB and each string argument at 1 KiB of UTF-8, on a character boundary; a
  line still over 60 KiB (text JSON escapes heavily, such as control characters)
  has its text cut further, after its arguments are dropped if they alone are
  over (the code stays). A non-UTF-8 byte Python kept from the command line or a
  path (a lone surrogate) is printed as U+FFFD, never as an escape a strict JSON
  parser rejects.
- Exit status 1, or 2 for a command line argparse refuses (its usage still goes
  to stderr); the entrypoint maps both to 4.
- If the image user cannot read the chart CSV, stderr names the mounted path
  and the OS error. The failure on stdout is `chart_bars_unreadable` with
  `reason: io`.

The harness's own failures and their codes:

The [executed 1.3.0/candidate contrasts](../CHANGELOG.md#executed-setting-and-self-stop-contrasts)
show the migration boundary: the candidate refuses three input settings the
old pair let run: a value for a title two inputs share, a color input given
as text, and an integer input outside its declared options. Non-numeric and
negative initial capital already failed
on the old pair; they now have coded setting refusals. All five candidate
setting failures are `setting_rejected`, catalog class `input`; the explicit
`runtime.error` self-stop is `strategy_runtime_error`, class `strategy`.
Both have entrypoint exit 4, so classify by the code/catalog rather than exit
alone. The original stdout/stderr and exact source/build identities were
retained; no old failure was rewritten to add new keys.

| Failure | `code` | `args` |
| --- | --- | --- |
| `--inputs` / `--overrides` not a JSON object or holding a boolean, `null`, array or object value, `--magnifier-dist` unknown, `--input-tf` / `--script-tf` / `--chart-tz` not UTF-8, a command line argparse refuses (exit 2) | `run_request_invalid` | `option`: the flag (`inputs`, `magnifier_samples`, ...) or `arguments` |
| `--ohlcv` unreadable, a missing column, a value that is not a number, a row with fewer cells than the header has names or with more, a quotation mark that its own cell doesn't close, times in another unit than milliseconds (seconds, or one behind the year 2099), a date without a time (`2025-12-01` or `20251201`), a price of 0 without `trades_at_zero`, an open or a close outside of the high and the low, a first or last timestamp ahead of the year 1, no bars | `chart_bars_unreadable` | `reason`: `io`, `columns`, `value`, `empty` |
| `--syminfo` unreadable or unusable (above) | `syminfo_unreadable` | `reason`: `io`, `not_json`, `not_object`, `value_type` |
| `syminfo.mincontract` not a positive finite number | `lot_grid_rejected` | |
| `--symbol-feeds` index or feed refused (one reason per refusal) | `symbol_feeds_refused` | `reason`: `timeframe_invalid`, `feed_not_increasing`, ... |
| a feed the engine refuses | the engine's code when it reports one, else `symbol_feeds_refused` | the engine's, else `reason`: `engine_refused` |
| the strategy library cannot be loaded, has another ABI, lacks an export or a setter, exports part of the checked settings API or another version of it | `strategy_library_incompatible` | `reason`: `load_failed`, `abi_missing`, `abi_mismatch`, `symbol_missing`, `setter_missing`, `settings_api_mismatch`; `missing`; `abi` |
| `strategy_create` returns no strategy (checked before any setter) | `strategy_create_failed` | |
| a setting the strategy refuses (below) | `setting_rejected` | `entrypoint`, `reason`, and `input` (the input's title) when the key is a title the strategy declares |
| a declared input the compiled strategy cannot honour | `setting_unsupported` | |
| anything else (a harness bug; its traceback on stderr) | `harness_internal_error` | |

Settings: a strategy library exporting the checked settings API
(`strategy_settings_api_version() == 1`, see `docs/checked-settings.md`) is created
with `strategy_create_checked` and configured with `strategy_set_input_checked` /
`strategy_set_override_checked`. A setting it refuses (an unknown input title or
override key, an enum or option outside its list, a value that does not parse or
is out of range) fails the run before it starts, with the text
`strategy_set_input: <message>` or `strategy_set_override: <message>` and code
`setting_rejected`, `args.reason` naming the message (`unknown_key`,
`invalid_input_option`, `expected_integer`, ...). A library exporting only part
of that API (`strategy_settings_api_version`, `strategy_create_checked`,
`strategy_set_input_checked`, `strategy_set_override_checked`) or another version
of it is refused before any setter (`strategy_library_incompatible`, `reason`
`settings_api_mismatch`). A library with none of it keeps the legacy setters,
which accepted some settings, ignored others and already failed some with
text-only errors; its report says for each setting that the library does not
tell it (see [Backtest fingerprint](#backtest-fingerprint)). The six measured
requests illustrate this change; they are not an exhaustive list of refusals.

The checked setters enforce the declared settings before the run, so send
values the strategy declares:

- a number outside the input's declared `minval` / `maxval`, or an override
  outside its range (a negative `initial_capital`): `setting_rejected`, `reason`
  `value_below_minimum` or `value_above_maximum`. Some legacy requests ran
  with out-of-range values, but the measured negative-capital request already
  failed later with a text-only run-spec error;
- an input this compiled strategy cannot honour (a default the transpiler could
  not resolve): `setting_unsupported` (the legacy getter took the value);
- a title two inputs share: `setting_rejected`, `reason` `ambiguous_key` (the
  legacy setter set both). Give the inputs unique titles in the Pine source;
- a color input given as text: `setting_rejected` with an integer-parse
  reason. The measured `"color.blue"` request reports `expected_integer`;
  source inspection gives `invalid_integer_or_trailing_bytes` for `"#FF0000"`,
  `"0xFF0000"` and `"black"`. These additional spellings were not run.
  Send the packed `0xAARRGGBB` value as a decimal integer instead, for example
  opaque red as `"4294901760"` (see [checked settings](../docs/checked-settings.md));
- an input value outside its declared `options`: `setting_rejected`, reason
  `invalid_input_option` for numeric/string inputs, or `invalid_enum_option`
  for enum inputs. Choose one of the declared options.

**Known diagnostic limit:** a `setting_rejected` refusal of a strategy
override carries `args.entrypoint: "strategy_set_override"` and
`args.reason`, but no override key. Its text also omits the key: the
non-numeric capital request reads
`strategy_set_override: expected a finite decimal number`. `args.input`
names an input only when the strategy declares that title, so an unknown
input title is not named. `setting_unsupported` carries `args: {}`. The
harness stops at the first refused setting, processing all inputs before
overrides. A host sending several overrides cannot derive the refused key
from the failure line alone.

Both inputs and overrides accept a JSON object whose values are strings or numbers; express booleans as lowercase "true" or "false" strings, because native JSON booleans, null, arrays and objects are rejected.

A value the checked setter cannot parse reads its own message, such as
`strategy_set_override: expected a finite decimal number`, where a legacy setter
that threw left `strategy_set_override: stod`. Whatever the library, a boolean,
`null`, array or object value in `--inputs` / `--overrides` is refused before any
setter (`run_request_invalid`, above) instead of reaching it as Python spells it
(`True`, `None`).

Mount a `strategy.pine` and the bundled `pineforge-codegen`
([source-available](https://github.com/pineforge-4pass/pineforge-codegen-oss),
`pip install pineforge-codegen`) transpiles it in-container. Advanced users may
instead mount a pre-transpiled `strategy.cpp` (the C++ must export the PineForge
C ABI in `<pineforge/pineforge.h>` — i.e. compile unchanged against
`libpineforge.a` into a strategy `.so` exporting the per-strategy C ABI). Inputs are
read-only mounts; the image performs no network I/O at run time.

## Output schema

```json
{
  "engine": "pineforge",
  "input": {
    "ohlcv":      "/in/ohlcv.csv",
    "bars":       672,
    "first_ts":   1777486500000,
    "last_ts":    1778090400000,
    "first_time": "2026-04-29 18:15 UTC",
    "last_time":  "2026-05-06 18:00 UTC"
  },
  "applied_inputs":    {},
  "applied_overrides": {},
  "applied_runtime": {
    "input_tf":          "",
    "script_tf":         "",
    "input_tf_seconds":  900,
    "script_tf_seconds": 900,
    "script_tf_ratio":   1,
    "needs_aggregation": false,
    "bar_magnifier":     false,
    "magnifier_samples": 4,
    "magnifier_dist":    "endpoints",
    "magnifier_volume_weighted": false,
    "trade_start_ms":    null,
    "chart_tz":          ""
  },
  "elapsed_seconds":   0.0031,
  "summary": {
    "total_trades":   48,
    "wins":           19,
    "losses":         29,
    "win_rate_pct":   39.5833,
    "net_pnl":        33.51,
    "avg_trade":      0.6981,
    "best_trade":     20.65,
    "worst_trade":    -5.41,
    "max_drawdown":   -20.76,
    "bars_processed": 672
  },
  "trades": [
    {
      "n":            1,
      "side":         "short",
      "entry_time":   1777524300000,
      "exit_time":    1777532400000,
      "entry_price":  1004.11,
      "exit_price":   1005.93,
      "qty":          1,
      "pnl":          -1.82,
      "pnl_pct":      -0.1813,
      "max_runup":    2.73,
      "max_drawdown": 3.21,
      "commission":   0,
      "entry_bar_index":   42,
      "exit_bar_index":    51,
      "open_at_end":       false,
      "entry_incarnation": 1,
      "entry_commission":  0
    }
  ],
  "diagnostics": {
    "warnings": [
      {
        "code": "symbol_facts_by_default",
        "args": {
          "facts": {"session": "24x7", "timezone": "UTC", "mintick": 0.01, "pointvalue": 1, "currency": "USD"},
          "hint":  "give them in the --syminfo file, or before the run with the strategy_set_syminfo functions"
        }
      }
    ]
  }
}
```

This is the report of the tutorial's strategy on its made-up prices, here with rounded numbers
and the first of its 49 trades alone. `total_trades` in `summary` counts closed trades, so
it says 48: the 49th is still open when the data end and has `open_at_end` true. A report
also holds `metrics`, `equity_curve` and the [`fingerprint`](#backtest-fingerprint); the
[report schema](../docs/pages/report-schema.md) names every key.

This run was given a strategy and a price file and nothing else. So it warns that it
took the facts of the symbol by default. Name them (`PINEFORGE_SYMINFO`), and the
warning is gone.

Where the figures can't be trusted though the run ended well, `read_first` stands right ahead of
`summary`: whole sentences, for example on hours that are cut at midnight. Whoever shows the
figures shows these first
([report schema](../docs/pages/report-schema.md#what-to-show-ahead-of-the-figures-report_read_first)).

## Backtest fingerprint

Every JSON report carries a `fingerprint` recording exactly what produced it —
reversible, no key required:

This is a schematic of the 1.4.0 provenance shape, not a measured
before/after result. Certified values are typed; unresolved rows use the
resolution records described below. The top-level `applied_inputs` and
`applied_overrides` remain wire-string echoes.

```json
"fingerprint": {
  "token":  "<base64 of the canonical provenance JSON>",
  "digest": "sha256:<hex>",
  "provenance": {
    "engine":   { "version_string": "...", "major": 1, "minor": 0, "patch": 0, "commit_sha": "..." },
    "feed":     { "canonicalization": "pf-ohlcv-barc-le-v1", "source_values_sha256": "..." },
    "codegen":  { "version": "...", "generated_cpp_sha256": "...", "transpiled_from_pine": true },
    "strategy": { "initial_capital": 1000000.0, "pyramiding": 1, "commission_type": "percent", "...": "all strategy() params, effective" },
    "inputs":   { "Fast Length": { "type": "int", "default": 12, "value": 8 }, "...": "declared inputs or explicit unresolved rows" },
    "applied":  { "inputs": { "Fast Length": 8 }, "overrides": {} },
    "runtime":  { "input_tf": "", "bar_magnifier": false, "...": "..." }
  }
}
```

`strategy` and `inputs` describe the effective parameter set where it can be
certified, with explicit unresolved records otherwise. A certified `value`
is the native effective value after setting overrides, or the default when
none was applied. `digest` identifies the full provenance document under the
given harness and build identities; it is not stable across release pairs
whose types, values, resolution records or identities differ.

`feed.source_values_sha256` identifies the primary OHLCV source by hashing a
versioned domain prefix followed by every parsed source row, in original order,
as little-endian `<5dq>` records (`open`, `high`, `low`, `close`, `volume`,
`timestamp`). The source identity is computed before validation-only start/end
slicing, so slice bounds remain a separate runtime concern. Paths, CSV newline
style, header order, and equivalent numeric spellings do not affect the hash.

### Canonical fingerprint JSON

`token` is base64 of the **canonical provenance JSON bytes**; `digest` is
`sha256:` plus the hex SHA-256 of those same bytes. Encoding is a direct
RFC 8785 / JCS-style canonical writer over the accepted value tree (not plain
`JSON.stringify`, which does not sort keys or implement full JCS). Over values
parsed under a JavaScript / IEEE-754 binary64 number model, the token bytes
match a JCS direct encoder for the types we accept:

| Rule | Behavior |
| --- | --- |
| Objects | Keys sorted by **UTF-16 code unit** order (JCS / ECMAScript), not Unicode code point; no whitespace. Each key is normalized once via base `str.__str__` to a plain built-in `str`; **duplicate normalized names fail closed** (`ValueError`) so distinct str-subclass keys that coexist only via custom `__eq__`/`__hash__` cannot emit the same JSON name twice (JS would silently drop one). Non-str keys raise `TypeError`. Own keys such as `"10"`, `"2"`, and `"__proto__"` are retained in lexical order (a naive object-rebuild + `JSON.stringify` reorders array-index keys and can drop `__proto__`). |
| Arrays | Element order preserved; no whitespace |
| Floats | ECMAScript `NumberToString` form for every **finite** IEEE-754 value (no trailing `.0` on integral floats, `±0` → `0`, scientific notation at ES thresholds: exponent &lt; -6 or ≥ 21). Float subclasses are normalized via base `float.__float__` first so hostile `__float__`/`__abs__`/comparison/`__repr__` hooks cannot alter math or emission. |
| Integers | Decimal digits only for exact integers inside the product safe-integer domain `[-(2⁵³-1), 2⁵³-1]` (= `Number.MIN/MAX_SAFE_INTEGER`). This is a **strict accepted-type policy** guaranteeing unique lossless integer identity across generic ECMAScript consumers — not a claim that every larger individual value must round as binary64. Exact integers outside the domain (e.g. int `2⁵³`) are **rejected** (`ValueError`); isolated binary64 values such as float `2⁵³` remain legal on the float path. Int subclasses (e.g. `IntEnum`) are normalized via base `int.__index__` to a plain built-in int before domain checks and digit emission, so hostile/`Enum.NAME` `__index__`/`__int__`/comparison/`__str__`/`__repr__`/`__format__` hooks cannot change the value or bypass rejection. Booleans are not integers. |
| Non-finite numbers | Rejected (`ValueError`) — not encoded as `null` |
| Strings | JSON control escapes + `"`/`\`; **raw valid Unicode** (no `ensure_ascii` `\uXXXX` for non-ASCII); U+2028/U+2029 and non-BMP stay as UTF-8 code points. Unpaired UTF-16 surrogates: **rejected**. Str subclasses are normalized via base `str.__str__` first so hostile `__str__`/`__iter__`/`encode` hooks cannot change emission, key order, or bypass surrogate rejection. |
| Bools / null | `true` / `false` / `null` |

The `{token,digest,provenance}` object shape and canonical encoder are
unchanged in 1.4.0. Typed provenance normalization changes the values
fed to that encoder, including explicit uncertainty; those changes can
change the token and digest.

**Verification (authoritative path):** base64-decode `token` to the canonical
UTF-8 JSON bytes and hash those bytes. `digest` is exactly `sha256:` plus the
hex SHA-256 of that same byte string — no re-serialization is required.
Decoded canonical token bytes are authoritative; the inlined
`fingerprint.provenance` is a convenience view of the same data.

**Re-canonicalization is not free-form `json.loads` / plain
`JSON.stringify`:** if a verifier rebuilds canonical JSON from a decoded
value tree, it must use an RFC 8785 / JCS **direct** encoder whose JSON
number model is IEEE-754 binary64 (ECMAScript `Number`). Default Python
`json.loads` is **not** sufficient for that path: canonical tokens such as
float `1e20` serialize as `100000000000000000000`, and plain `json.loads`
yields a Python `int` outside the product integer domain, which this helper
correctly **rejects** rather than rounding. Project tests that exercise
verifier reconstruction use `json.loads(text, parse_int=float)` so
integral-looking tokens re-enter as binary64 floats before re-encoding.

**Out-of-domain provenance yields no fingerprint** under existing callers:
`build_fingerprint` raises, `docker/run_json.py` sets `fingerprint` to
`null`, and `scripts/run_strategy.py` skips writing a fingerprint file.

**Residual intentional fail-closed cases:** non-finite numbers, exact
integers outside the product safe-integer domain, unpaired surrogates
(invalid I-JSON / UTF-8), and object keys that collide after `str.__str__`
normalization (duplicate normalized JSON names).

`strategy` and `inputs` hold what the strategy library itself tells: the harness
asks it with `strategy_get_effective_settings` (see
[checked settings](../docs/checked-settings.md)). Of the C++ file only the digest
is recorded; no setting is read from its text. The entrypoint records in
`codegen.transpiled_from_pine` whether it translated the Pine script during this
run; generated-looking C++, comments and caller assertions do not establish
origin. For supplied C++, `strategy_get_effective_settings` belongs to the
strategy translation unit, so its native receipt is self-attested rather than
independent verification.

A library without the checked settings API cannot be asked. Its run goes, and
the fingerprint says for each setting that the library does not tell it. Each of
the ten strategy() parameters is `null` in `strategy`, with its record under
`strategy_resolution`, and `inputs` has one row for each input the run gave:

```json
"Fast Length": {
  "type": "unknown",
  "default": null,
  "value": null,
  "resolution": {
    "status": "unresolved",
    "reason": "foreign_unverified_source",
    "raw_default": null
  }
}
```

Here `null` means not told, not a claimed native value. What the run gave stays
under `applied` as the text it was given; the top-level wire echoes are
unchanged. The records are part of the canonical token and digest, so these
reports retain a fingerprint. Regenerate the strategy with the paired codegen
and engine to obtain the values.

| Reason | When a setting has it |
|---|---|
| `foreign_unverified_source` | The library does not confirm the setting: it has no checked settings API, or it comes from supplied C++ and says itself that it cannot honour this input. `raw_default` holds the default it names, `null` where it names none; an applied value keeps its wire string. |

A malformed checked receipt or a non-canonical checked source selector makes the
complete fingerprint `null`. A receipt with any repeated title is ambiguous and
likewise gives `fingerprint: null`, even if the backtest itself succeeds.
For the demonstrated repeated-title script, giving the two inputs distinct
titles is the source-derived remedy and is expected to restore the
fingerprint. The retained sample did not execute the renamed variant.

Decode the token to inspect the canonical provenance JSON:

```bash
jq -r '.fingerprint.token' report.json | base64 -d | jq .
```

To verify `digest` without rebuilding JSON, hash the decoded token bytes
directly (for example `base64 -d | shasum -a 256`).

## Exit codes

| Code | Meaning |
| ---: | ------- |
|  `0` | Success — JSON report, C++ in transpile-only mode, or empty stdout after a build-only run |
|  `2` | Missing input mount, a setting refused at the start (one auxiliary feed variable without the other, or `PINEFORGE_TV_COMPAT`), or a mounted `strategy.cpp` refused by attestation or the allowlist (one `run_request_invalid` line on stdout for either C++ refusal) |
|  `3` | Copy of `strategy.cpp`, `g++` compile or selected inventory binding failed, including a stop by a limit the host applied (no cause is inferred) |
|  `4` | Backtest aborted at runtime, a compile guard refused its settings or stopped compilation, or a build-only request or manifest failed |
|  `5` | Transpile failed (unsupported Pine construct or syntax error) |

When the C++ was written by the converter (from a `strategy.pine`) and the
compiler names an error, the lines under `[pineforge] compile failed` say that
this is a fault of PineForge, quote the compiler's first `error: ` line and say
where to report it. A limit of the host that makes the compiler name an error
gets the same lines. A mounted `strategy.cpp` gets none of them.

## Smoke test

The repo's `tutorial/macd/strategy.pine` and
`tutorial/data/made_up_15m_7d.csv` make a convenient smoke pair:

```bash
docker run --rm \
  -v $(pwd)/tutorial/macd/strategy.pine:/in/strategy.pine:ro \
  -v $(pwd)/tutorial/data/made_up_15m_7d.csv:/in/ohlcv.csv:ro \
  pineforge | jq '.summary'
```

## Notes

- Linux-only image (Debian 13, trixie). Run on macOS / Windows via Docker Desktop
  ([how](https://github.com/pineforge-4pass/pineforge-release#on-windows-and-on-a-mac)) or any other amd64/arm64 OCI runtime.
- The image bundles `libeigen3-dev` for the matrix-typed PineScript
  surface, even when your strategy does not touch it; `<Eigen/...>`
  must resolve at compile time because `<pineforge/engine.hpp>`
  transitively includes it.
- Reproducibility: the libpineforge inside the image is pinned by the
  image SHA, and its `io.pineforge.engine.version` /
  `io.pineforge.codegen.version` labels name the pair. Pull a release tag
  (`ghcr.io/pineforge-4pass/pineforge-release:X.Y.Z`) for stable backtests.
