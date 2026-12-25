"""Hand run_strategy.py's engine run to the C++ program pineforge-run.

select() checks the whole request before a backtest starts. When the program
can carry it, ProgramStrategy stands where Strategy stands: run() takes the same
keywords, writes them as the program's options and files, starts the program
and returns the report in the shape Strategy.run gives. The strategy
library is only asked what it declares; it never runs in this process.
"""

from __future__ import annotations

import ctypes
from functools import cached_property
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
from types import SimpleNamespace

PROGRAM_ENV = "PINEFORGE_STRATEGY_PROGRAM"

# Strategy.run keywords that reach the program, are checked here before it
# starts, or, like loop_timing, are filled from its report.
CARRIED = frozenset({
    "strategy_overrides", "trade_start_time_ms", "ohlcv_start_ms", "ohlcv_end_ms",
    "input_tf", "script_tf", "chart_timezone",
    "bar_magnifier", "magnifier_samples", "magnifier_distribution",
    "magnifier_volume_weighted",
    "syminfo_timezone", "syminfo_session", "syminfo_type", "syminfo_strings",
    "syminfo_metadata", "syminfo_mintick", "syminfo_pointvalue",
    "report_terminal_quote", "report_terminal_quote_source_sha256",
    "aux_security_ohlcv_csv", "aux_security_input_tf", "aux_security_source_file_sha256",
    "aux_security_finer_ohlcv_csv", "aux_security_finer_input_tf",
    "aux_security_finer_source_file_sha256",
    "request_feed_before_ms", "native_security_feeds", "probe_requests", "magnifier_chart",
    "loop_timing",
})
# A keyword that sets nothing by itself: the file behind the exchange rates, and
# the chart's bars that daily rates begin with. Those rates are refused when
# they are in use.
SETS_NOTHING = frozenset({"account_currency_fx_source_sha256", "chart_opens"})
DISTRIBUTIONS = {"UNIFORM", "COSINE", "TRIANGLE", "ENDPOINTS", "FRONT_LOADED", "BACK_LOADED"}
QUOTE_KEYS = ("report_terminal_quote_time_ms", "report_terminal_quote_close")
# Symbol fact -> its key in the feed index.
FACT_KEYS = {"canonical": "tickerid", **{key: key for key in (
    "valid", "type", "timezone", "country", "session", "session_kind", "regular_hours",
    "extended_hours", "session_calendar", "currency", "trading_hours", "pro_name",
    "mintick", "pointvalue")}}
# Failure codes of the program's own, before a run or after it. The engine
# gives none of them, so the run in this process has no text for them either.
PROGRAM_CODES = {"run_request_invalid", "chart_bars_unreadable", "syminfo_unreadable",
                 "strategy_create_failed", "harness_internal_error", "report_post_execution_failed"}
# What the strategy library reads by itself, in either process.
LIBRARY_ENV = {"PINEFORGE_COMMAND_SCRATCH_DIR", "PINEFORGE_COMMAND_SCRATCH_MAX_BYTES",
               "PF_SCRATCH_WINDOW_BYTES", "PF_SEC_TRACE"}
# Runner options supplied by the environment that _call does not forward.
# An automatic memory estimate cannot stand in for a requested limit.
RUNNER_OPTIONS = (
    "PINEFORGE_MEMORY_LIMIT_BYTES", "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES",
    "PINEFORGE_WORK_FILE_LIMIT_BYTES", "PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES",
    "PINEFORGE_MEMORY_RECORD", "PINEFORGE_LIMIT_TA_LOOKBACK",
    "PINEFORGE_LIMIT_ARRAY_ELEMENTS", "PINEFORGE_LIMIT_MATRIX_ELEMENTS",
    "PINEFORGE_LIMIT_MAP_PAIRS", "PINEFORGE_MAX_INVENTORY_BYTES",
    "PINEFORGE_REPORT_CHANNEL", "PINEFORGE_STRATEGY_SO_SHA256",
)
# The program says this on standard error whenever it is given symbol texts.
PROTOCOL_LINE = "pineforge: runner syminfo protocol="
BAR = "<5dq"  # open, high, low, close, volume, time: the engine's own bar


def _build(build):
    """Only an explicit request may build a missing program."""
    import fcntl

    with open(build / "pineforge-run.lock", "w", encoding="ascii") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if (build / "bin" / "pineforge-run").is_file():
            return
        try:
            made = subprocess.run(["cmake", "--build", str(build), "--target", "pineforge-run",
                                   "--parallel", str(min(os.cpu_count() or 2, 8))],
                                  stdin=subprocess.DEVNULL, capture_output=True, text=True)
        except OSError as error:
            sys.exit(f"error: --runner program: building it failed: {error}")
        if made.returncode:
            sys.exit(f"error: --runner program: building it failed: {(made.stdout + made.stderr)[-600:]}")


def _program_of(harness):
    """Where the program lies: in the build folder of a checkout, or beside the
    harness where a release is installed."""
    built = harness.REPO_ROOT / "build" / "bin" / "pineforge-run"
    installed = harness.HARNESS_DIR and harness.HARNESS_DIR / "pineforge-run"
    return installed if installed and installed.is_file() and not built.is_file() else built


def select(harness, strategy, library, trades_path, settings, *, required, trade_reasons):
    """Return the program for both starts, or None to keep the in-process strategy."""
    def unavailable(reason):
        if required:
            sys.exit(f"error: --runner program {reason}")
        print(f"engine.runner: ctypes (pineforge-run {reason})", file=sys.stderr)

    gaps = [name for name, value in settings.items()
            if name not in CARRIED and name not in SETS_NOTHING and _in_use(name, value)]
    if trade_reasons:
        gaps.append("--trade-reasons-csv")
    if os.environ.get(harness.REPORT_SINK_ENV) == "1":
        gaps.append(harness.REPORT_SINK_ENV)
    gaps.extend(name for name in RUNNER_OPTIONS if name in os.environ)
    samples = int(settings.get("magnifier_samples") or 4)
    if not 2 <= samples <= 2147483647:
        gaps.append("magnifier_samples (outside 2..2147483647)")
    instrument = _instrument(settings, gaps)
    if gaps:
        return unavailable("does not carry: " + ", ".join(gaps))

    build = harness.REPO_ROOT / "build"
    configured = os.environ.get(PROGRAM_ENV)
    executable = _program_of(harness)
    if configured:
        configured = Path(configured).absolute()
        if required or (configured.is_file() and os.access(configured, os.X_OK)):
            executable = configured
    elif required and build.is_dir() and not executable.is_file():
        _build(build)
    if not executable.is_file() or not os.access(executable, os.X_OK):
        return unavailable(f"has no program at {executable}; {PROGRAM_ENV} names another place")
    digest = harness._sha256_file(executable)
    if digest is None:
        return unavailable(f"cannot be read at {executable}")
    program = ProgramStrategy(harness, strategy, library, trades_path, executable, digest, instrument)
    try:
        gaps = program.missing_options(settings)
    except (RuntimeError, ValueError, KeyError) as error:
        return unavailable(f"cannot report its capabilities: {error}")
    if gaps:
        return unavailable("does not carry: " + ", ".join(dict.fromkeys(gaps)))
    if not required:
        print(f"engine.runner: program ({executable})", file=sys.stderr)
    return program


def _in_use(name, value):
    if name == "path_order" and str(value).lower() == "auto":
        return False
    return value is not None and value is not False


def _ends_with_this_process():
    """What a child does before the program starts: ask the kernel to kill it
    when this process ends, however that happens. Linux only."""
    if not sys.platform.startswith("linux"):
        return None
    prctl = ctypes.CDLL(None, use_errno=True).prctl
    prctl.argtypes = [ctypes.c_int] + [ctypes.c_ulong] * 4
    set_parent_death_signal, parent = 1, os.getpid()

    def prepare():
        # This process may have ended before the request was made.
        if (prctl(set_parent_death_signal, int(signal.SIGKILL), 0, 0, 0) != 0
                or os.getppid() != parent):
            os._exit(1)
    return prepare


def _binary_bars(bars):
    """Whether the program's binary reader takes these bars: finite prices, a
    volume that is a number from 0 up or NaN, and each bar later than the last."""
    before = -math.inf
    for open_, high, low, close, volume, stamp in struct.iter_unpack(BAR, bars):
        if (not math.isfinite(open_ + high + low + close) or volume < 0
                or volume == math.inf or not stamp > before):
            return False
        before = stamp
    return True


def _write_chart(folder, bars, count):
    """The chart's bars as the program reads them, every double exact: their
    bytes when its binary reader takes them, else CSV."""
    if not count or not _binary_bars(bars):
        return ["--ohlcv", _write_bars(folder / "chart.csv", bars)]
    path = folder / "chart.bin"
    with path.open("wb") as stream:
        stream.write(bars)
    _write_json(folder / "chart.bin.json", {
        "format": "pf_bar_t/v1", "record_size": struct.calcsize(BAR), "count": count,
        "first_ts": bars[0].timestamp, "last_ts": bars[count - 1].timestamp,
        "symbol": "", "tf": "1", "sha256": hashlib.sha256(bars).hexdigest()})
    return ["--ohlcv-bin", str(path)]


def _cell(value):
    """A value in a file of the feed index, where an empty cell means there is none."""
    return "" if math.isnan(value) else repr(value)


def _write_bars(path, bars, closes=None, extras=()):
    """Bars as CSV. repr keeps every double exact. closes adds the time_close
    column of a feed index, and extras, (name, values) pairs, its further ones."""
    names = ["timestamp", "open", "high", "low", "close", "volume"]
    if closes is not None:
        names += ["time_close", *(name for name, _ in extras)]
        closes = iter(closes)
    with path.open("w", encoding="ascii") as stream:
        stream.write(",".join(names) + "\n")
        for index, (*prices, volume, stamp) in enumerate(struct.iter_unpack(BAR, bars)):
            cells = [str(stamp), *map(repr, prices), repr(volume)]
            if closes is not None:
                cells[-1:] = [_cell(volume), str(next(closes)),
                              *(_cell(values[index]) for _, values in extras)]
            stream.write(",".join(cells) + "\n")
    return str(path)


def _write_json(path, document):
    path.write_text(json.dumps(document), encoding="utf-8")
    return str(path)


def _instrument(settings, gaps):
    """The --syminfo document: what the harness sets one call at a time."""
    info, numbers = {}, {}

    def positive(key, number, name):
        if 0 < number < math.inf:
            info[key] = number
        else:
            gaps.append(f"{name} (not a positive number)")  # the program refuses it

    for key, value in (settings.get("syminfo_metadata") or {}).items():
        try:
            number = float(value)
        except (TypeError, ValueError):
            continue  # the harness sends nothing for it either
        if key in ("qty_step", "mincontract"):
            positive(key, number, f"syminfo_metadata {key}")
        else:
            numbers[str(key)] = number if math.isfinite(number) else str(number)
    if settings.get("report_terminal_quote") is not None:
        # The harness sets these two after every other number.
        for key, value in zip(QUOTE_KEYS, settings["report_terminal_quote"]):
            numbers.pop(key, None)
            numbers[key] = float(value)
    if numbers:
        info["syminfo_metadata"] = numbers
    texts = {}
    if settings.get("syminfo_type"):
        texts["type"] = str(settings["syminfo_type"])
    strings = {str(key): str(value) for key, value
               in (settings.get("syminfo_strings") or {}).items()
               if value is not None and str(value)}
    if strings:
        texts["strings"] = strings
    if texts:
        info["_pineforge_runner_syminfo"] = texts
    for key in ("timezone", "session"):
        if settings.get("syminfo_" + key):
            info[key] = str(settings["syminfo_" + key])
    for key in ("mintick", "pointvalue"):
        if settings.get("syminfo_" + key) is not None:
            positive(key, float(settings["syminfo_" + key]), "syminfo_" + key)
    return info


def _object(pairs):
    """An equity point becomes its time, the one part of it that is used: a
    long chart has millions of them."""
    if len(pairs) > 1 and pairs[0][0] == "time_ms" and pairs[1][0] == "equity":
        return pairs[0][1]
    return dict(pairs)


def _number(value):
    """The program writes null for a value that is not finite."""
    return math.nan if value is None else float(value)


def _trade(row):
    """One trade in the shape of the harness's _report_to_dict."""
    trade = {name: int(row[name]) for name in (
        "entry_time", "exit_time", "entry_bar_index", "exit_bar_index", "entry_incarnation")}
    trade.update((name, _number(row[name])) for name in (
        "entry_price", "exit_price", "pnl", "pnl_pct", "max_runup", "max_drawdown", "qty",
        "commission", "entry_commission"))
    trade["is_long"] = row["side"] == "long"
    trade["open_at_end"] = bool(row["open_at_end"])
    return trade


class ProgramStrategy:
    """Strategy's place in run_strategy.py, with the program behind it.

    harness is the running run_strategy module, strategy its Strategy for
    library. Entering it removes what an earlier run left beside trades_path;
    leaving it removes the bars and the reports of this one."""

    def __init__(self, harness, strategy, library, trades_path, executable, digest, instrument):
        self.harness, self.strategy, self.library = harness, strategy, library
        self.lib = strategy.lib
        self.declares_bar_magnifier = strategy.declares_bar_magnifier
        self.program, self.digest, self.instrument = executable, digest, instrument
        self.trades_files = (*harness._trade_csv_paths(trades_path), harness._tv_figures_path(trades_path))
        self.folder = trades_path.with_name(trades_path.name + ".program")
        self.memory_record = trades_path.with_name(trades_path.name + ".memory.json")
        self.prepared = None
        self.finer_is_empty = False
        self.starts = 0

    def __enter__(self):
        for path in (*self.trades_files, self.memory_record):
            path.unlink(missing_ok=True)
        shutil.rmtree(self.folder, ignore_errors=True)
        self.folder.mkdir()
        # The program has no version of its own to ask for. It refuses a library
        # of another engine interface, so the library's version stands here.
        version = self.harness.engine_version(self.lib)["version_string"] or "unknown"
        print(f"engine.runner: program {version} {self.digest[:12]}")
        return self

    def __exit__(self, *failure):
        # Also after an error: the record of the last start, when there is one.
        if self.memory_record.exists():
            line = self.memory_record.read_text(encoding="utf-8").strip()
            if line:
                print(f"engine.memory: {line}")
        shutil.rmtree(self.folder, ignore_errors=True)

    @cached_property
    def has_trade_totals(self):
        return "--trade-totals" in self.takes

    @cached_property
    def has_memory_record(self):
        return (hasattr(self.lib, "strategy_memory_plan_v1")
                and hasattr(self.lib, "strategy_set_report_sink_v1")
                and self._knows("--process-memory-limit", "auto",
                                "--memory-record", str(self.folder / "asked")))

    @cached_property
    def takes(self):
        """The newer options, and parts of the feed index, that the program lists
        for this library. It has to be asked: an older program has no list, and
        passes over recorded series in the index without a word."""
        asked = self._call(["--so", str(self.library), "--capabilities-json"],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if asked.returncode != 0:
            raise RuntimeError(f"{self.program} did not accept {self.library}")
        return json.loads(asked.stdout)["capabilities"].get("options", [])

    def missing_options(self, settings):
        """Check the library and the program together before touching any output."""
        gaps = []
        if not self.has_trade_totals and hasattr(self.lib, "strategy_set_trade_totals_fd_v1"):
            gaps.append("--trade-totals")
        if (hasattr(self.lib, "strategy_initial_capital")
                and not hasattr(self.lib, "strategy_settings_api_version")):
            # Without a settings receipt the program reports null for the capital.
            gaps.append("initial_capital")
        if "--aux-security-finer-feed" not in self.takes:
            gaps.extend(name for name in ("aux_security_finer_ohlcv_csv", "aux_security_finer_input_tf")
                        if settings.get(name) is not None)
        if settings.get("magnifier_chart") is not None and "--magnifier-chart" not in self.takes:
            gaps.append("magnifier_chart")
        requests = settings.get("probe_requests")
        if requests:
            if requests["recorded"] and "recorded" not in self.takes:
                gaps.append("probe_requests (recorded request series)")
            if any(feed["extras"] for feed in requests["feeds"]) and "extras" not in self.takes:
                gaps.append("probe_requests (extra feed columns)")
            for symbol in requests["symbols"]:
                for field, value in symbol["facts"]:
                    if (field, str(value)) != ("valid", "true") and (
                            field not in FACT_KEYS or str(value) == ""):
                        gaps.append(f"probe_requests (symbol fact {field})")
        return gaps

    def _knows(self, *options):
        """Whether the program takes these options with these values. Without a
        strategy library it only reads its options: its refusal names an option
        it does not know or whose value it does not take, or else the library."""
        asked = self._call(options, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        said = asked.stdout + asked.stderr  # the refusal's record goes to standard output
        return not any(name.encode() in said for name in options if name.startswith("--"))

    def _call(self, options, **streams):
        env = {name: value for name, value in os.environ.items()
               if name in LIBRARY_ENV or not name.startswith(("PINEFORGE_", "PF_"))}
        try:
            return subprocess.run([str(self.program), *options], stdin=subprocess.DEVNULL,
                                  env=env, preexec_fn=_ends_with_this_process(), **streams)
        except OSError as error:
            raise RuntimeError(f"cannot start {self.program}: {error.strerror or error}") from None

    def run(self, bars_csv, params=None, **settings):
        """Strategy.run, made by the program."""
        # A second start differs only in its time: the files are written once.
        start_ms = self.harness._trade_start_timestamp(settings.pop("trade_start_time_ms", None))
        loop_timing = settings.pop("loop_timing", None)
        if self.prepared is None or self.prepared[0] != (bars_csv, params, settings):
            self.prepared = (bars_csv, params, settings), self._options(bars_csv, params or {}, settings)
        options = list(self.prepared[1])
        if start_ms is not None:
            options += ["--trade-start-ms", str(start_ms)]
        self.starts += 1
        totals = self.folder / f"totals-{self.starts}"
        if self.has_trade_totals:
            options += ["--trade-totals", str(totals)]
        self.memory_record.unlink(missing_ok=True)
        if self.has_memory_record:
            options += ["--process-memory-limit", "auto", "--memory-record", str(self.memory_record)]
        document = self._start(options)
        result = self._result(document, settings)
        if self.has_trade_totals and result["trades"]:
            self._add_totals(totals, result["trades"])
        seconds = document.get("elapsed_seconds")
        if loop_timing is not None and seconds is not None:
            # From the end of the program's set-up (bars read, settings given)
            # to the end of the engine's run. Writing the report is not in it.
            # The program rounds it to four decimals.
            loop_timing["engine_loop_seconds"] = seconds
        return result

    def _options(self, bars_csv, params, settings):
        """The program's options for these settings; the files they name go into
        the folder. The chart, the auxiliary feeds and the own feeds are read in
        Strategy.run's order, so of two broken files the same one is named."""
        get, harness = settings.get, self.harness
        overrides = {str(key): harness._strategy_override_text(value)
                     for key, value in (get("strategy_overrides") or {}).items()}
        bars, count, _ = harness._load_bars(Path(bars_csv), ohlcv_start_ms=get("ohlcv_start_ms"),
                                            ohlcv_end_ms=get("ohlcv_end_ms"), library=self.lib)
        options = ["--so", str(self.library), *_write_chart(self.folder, bars, count),
                   "--inputs", json.dumps(self._inputs(params)),
                   "--overrides", json.dumps(overrides)]
        del bars
        for name, option in (("input_tf", "--input-tf"), ("script_tf", "--script-tf"),
                             ("chart_timezone", "--chart-tz")):
            if get(name):
                options += [option, str(get(name))]
        samples = int(get("magnifier_samples") or 4)
        magnify = self.declares_bar_magnifier if get("bar_magnifier") is None else get("bar_magnifier")
        shape = str(get("magnifier_distribution") or "ENDPOINTS").upper()
        options += ["--bar-magnifier", "true" if magnify else "false",
                    "--magnifier-samples", str(samples),
                    "--magnifier-dist", shape.lower() if shape in DISTRIBUTIONS else "endpoints"]
        if magnify and (get("magnifier_volume_weighted") or shape == "VOLUME_WEIGHTED"):
            options.append("--magnifier-volume-weighted")
        if self.instrument:
            options += ["--syminfo", _write_json(self.folder / "syminfo.json", self.instrument)]
        if get("aux_security_ohlcv_csv") is not None or get("aux_security_input_tf") is not None:
            bars, *_ = harness._checked_aux_bars(
                Path(get("aux_security_ohlcv_csv")), get("request_feed_before_ms"),
                get("aux_security_source_file_sha256"), library=self.lib)
            options += ["--aux-security-feed", _write_bars(self.folder / "aux.csv", bars),
                        "--aux-security-input-tf", str(get("aux_security_input_tf"))]
            del bars
        if get("aux_security_finer_ohlcv_csv") is not None:
            options += self._finer_feed(settings)
        index = self._feed_index(settings)
        if index is not None:
            options += ["--symbol-feeds", _write_json(self.folder / "feeds.json", index)]
        chart = get("magnifier_chart")
        if chart is not None:
            path = Path(chart["path"])
            if harness._sha256_file(path) != chart["source_file_sha256"]:
                raise RuntimeError("daily chart changed after magnifier planning")
            bars, *_ = harness._load_bars(path, ohlcv_start_ms=chart["first_ms"],
                                          ohlcv_end_ms=chart["last_ms"], library=self.lib)
            options += ["--magnifier-chart", _write_bars(self.folder / "daily.csv", bars)]
        return options

    def _finer_feed(self, settings):
        """The options of the second auxiliary feed, after Strategy.run's checks."""
        bars, count, _, digest, has_rows = self.harness._load_aux_bars_snapshot(
            Path(settings["aux_security_finer_ohlcv_csv"]),
            before_ms=settings.get("request_feed_before_ms"), library=self.lib)
        if settings.get("aux_security_finer_source_file_sha256") not in (None, digest):
            raise RuntimeError("second auxiliary request.security OHLCV export changed "
                               "after metadata resolution")
        if not has_rows:
            raise ValueError("second auxiliary request.security OHLCV export contains no bars")
        self.finer_is_empty = not count
        if self.finer_is_empty:
            return []  # the library takes no bars as no feed, the program refuses the file
        return ["--aux-security-finer-feed", _write_bars(self.folder / "finer.csv", bars),
                "--aux-security-finer-input-tf", str(settings["aux_security_finer_input_tf"])]

    def _inputs(self, params):
        """The inputs as Strategy.run binds them, without those the strategy does
        not declare: its library keeps such a value and never reads it, while
        the program refuses it. An older library lists no names; it gets all."""
        inputs = self.strategy.corpus_inputs(params)
        state = self.lib.strategy_create(b"{}")
        try:
            declared = self.harness.declared_pine_input_names(self.lib, state)
        except RuntimeError:
            return inputs
        finally:
            self.lib.strategy_free(state)
        unknown = [name for name in inputs if name not in declared]
        if unknown:
            print(f"  inputs: not declared by the strategy, not passed on: {', '.join(unknown)}")
        return {name: value for name, value in inputs.items() if name in declared}

    def _feed_index(self, settings):
        """The --symbol-feeds index: other symbols' facts and feeds, what other
        requests returned, and the chart instrument's own higher-timeframe bars.
        None when there is nothing of these."""
        symbols, recorded, own, self.own_feed_names = {}, [], {}, {}
        for timeframe, feed in sorted((settings.get("native_security_feeds") or {}).items()):
            timeframe = str(timeframe)
            bars, count, _, digest, _ = self.harness._load_aux_bars_snapshot(
                Path(feed["path"]), before_ms=settings.get("request_feed_before_ms"), library=self.lib)
            if feed.get("source_file_sha256") not in (None, digest):
                raise RuntimeError("native request.security OHLCV export changed after "
                                   f"metadata resolution: {timeframe}")
            if count <= 0:
                raise ValueError(
                    f"native request.security OHLCV export for {timeframe} contains no bars")
            # The library takes no close for these bars. The program only checks
            # that one is there, so each bar closes where the next one opens.
            name = f"own-{timeframe}.csv"
            _write_bars(self.folder / name, bars, (bars[i].timestamp if i < count else ""
                                                   for i in range(1, count + 1)))
            del bars
            # D is 1D, and of two feeds at one timeframe the library keeps the later.
            frame = "1" + timeframe if timeframe in ("D", "W", "M", "S") else timeframe
            own[frame], self.own_feed_names[frame] = name, timeframe
        requests = settings.get("probe_requests") or {"symbols": (), "feeds": (), "recorded": ()}
        for number, series in enumerate(requests["recorded"]):
            name = f"recorded-{number}.csv"
            with (self.folder / name).open("w", encoding="ascii") as stream:
                stream.write("chart_open_ms,value\n")
                stream.writelines(f"{stamp},{_cell(value)}\n" for stamp, value
                                  in zip(series["open_ms"], series["values"]))
            recorded.append({"key": series["key"], "file": name})
        for symbol in requests["symbols"]:
            facts = {}
            for field, value in symbol["facts"]:
                if (field, str(value)) == ("valid", "true"):
                    continue  # the library treats a symbol as valid unless told otherwise
                if field in ("mintick", "pointvalue"):
                    facts[field] = float(value)
                else:
                    facts[FACT_KEYS[field]] = str(value)
            symbols[symbol["symbol"]] = {"syminfo": facts, "feeds": {}}
        for number, feed in enumerate(requests["feeds"]):
            extras = feed["extras"]
            name = f"symbol-{number}.csv"
            _write_bars(self.folder / name, feed["bar_array"], feed["close_ms"], extras)
            entry = symbols.setdefault(feed["symbol"], {"syminfo": {}, "feeds": {}})
            entry["feeds"][feed["timeframe"]] = name
            if extras:
                entry.setdefault("extras", {})[feed["timeframe"]] = [column for column, _ in extras]
        if not symbols and not own and not recorded:
            return None
        return {"symbols": symbols, **({"own_feeds": own} if own else {}),
                **({"recorded": recorded} if recorded else {})}

    def _start(self, options):
        """Run the program and return its report; raise what the harness raises
        for a run that failed."""
        output, errors = self.folder / "report.json", self.folder / "errors.txt"
        with output.open("wb") as report, errors.open("wb") as messages:
            status = self._call(options, stdout=report, stderr=messages).returncode
        text = errors.read_text(encoding="utf-8", errors="replace")
        lines = [line for line in text.splitlines() if not line.startswith(PROTOCOL_LINE)]
        for line in lines:
            print(line, file=sys.stderr)
        with output.open(encoding="utf-8") as report:
            if status == 0:
                return json.load(report, object_pairs_hook=_object)
            try:
                failure = json.load(report)
            except ValueError:
                failure = None
        if not isinstance(failure, dict) or "error" not in failure:
            how = f"signal {-status}" if status < 0 else f"exit code {status}"
            last = next((line for line in reversed(lines) if line.strip()), "no message")
            raise RuntimeError(f"pineforge-run ended with {how} and no report: {last}")
        raise self._failure(str(failure["error"]), failure.get("code"), failure.get("args"))

    def _failure(self, text, code, args):
        """The error Strategy.run raises for the same failure, in its words."""
        text = re.sub(r"^--symbol-feeds: the engine refused the recorded series",
                      "engine rejected recorded series", text)
        if text.startswith("engine rejected the chart's own bars:"):
            text = "engine rejected the chart's own bars"
        own = re.match(r"--symbol-feeds: the engine refused the chart's own feed at ([^\s:]+)", text)
        if own:
            text = ("engine rejected native request.security feed "
                    + self.own_feed_names.get(own[1], own[1]) + text[own.end():])
        elif code in PROGRAM_CODES or text.startswith("--"):
            text = f"pineforge-run: {text}"
        elif not text.startswith("engine rejected "):
            text = "pineforge engine rejected run" + (f": {text}" if text else "")
        error = RuntimeError(text)
        if code:
            error.run_failure_code = code
            error.run_failure_args = json.dumps(args or {})
        return error

    def _result(self, document, settings):
        """The report as the dict Strategy.run returns."""
        found, trades = document["diagnostics"], document["trades"]
        provenance = (document.get("fingerprint") or {}).get("provenance", {})
        for index, row in enumerate(trades):
            trades[index] = _trade(row)
        result = {
            "total_trades": len(trades),
            "net_profit": _number(document["summary"]["net_pnl"]),
            "initial_capital": provenance.get("strategy", {}).get("initial_capital"),
            "largest_win_pct": _number(document["metrics"]["all"]["largest_win_pct"]),
            "largest_loss_pct": _number(document["metrics"]["all"]["largest_loss_pct"]),
            **{name: int(found[name]) for name in (
                "input_bars_processed", "script_bars_processed", "magnifier_sub_bars_total",
                "magnifier_sample_ticks_total", "bar_magnifier_enabled")},
            "trades": trades, "trace": [], "trace_names": [], "broker_state_hash": [],
            "equity_curve_time_ms": document["equity_curve"],
        }
        if self.finer_is_empty:
            result["aux_security_finer_no_rows_before_end"] = True
        quote = settings.get("report_terminal_quote")
        if quote is not None:
            result["report_terminal_quote"] = {
                "time_ms": int(quote[0]), "close": float(quote[1]),
                "source_file_sha256": settings.get("report_terminal_quote_source_sha256") or "",
                "applied": self.harness._report_terminal_quote_applied(result, quote)}
        # The harness splits a library's warnings; these are the same texts.
        warnings, diagnostics = json.dumps(found.get("warnings", [])), {}
        self.harness._add_run_warnings(
            SimpleNamespace(strategy_get_run_warnings=lambda state: warnings), None, diagnostics)
        if diagnostics:
            result["diagnostics"] = diagnostics
        return result

    def _add_totals(self, path, trades):
        """The kernel's running profit of each trade: a double per trade, alone
        or followed by eight more bytes that nothing here reads."""
        size = path.stat().st_size
        form = {8: "=d", 16: "=d8x"}.get(size / len(trades))
        if form is None:
            raise RuntimeError(f"trade totals file has {size} bytes for {len(trades)} trades")
        record = struct.Struct(form)
        with path.open("rb") as stream:
            for trade in trades:
                trade["_engine_total"], = record.unpack(stream.read(record.size))
