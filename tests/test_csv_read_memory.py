# SPDX-License-Identifier: Apache-2.0
"""The most memory a reader of a CSV of bars holds, in bytes a row.

usage: test_csv_read_memory.py ROAD [pineforge-run-test] [strategy library]
"""
import contextlib
import ctypes
import fcntl
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace

from kept_pages import on_one_processor

ROOT = Path(__file__).resolve().parents[1]
ROWS = 2_000_000
START = 1_577_836_800_000
MINUTE = 60_000
COLUMNS = ["timestamp", "open", "high", "low", "close", "volume"]
PINNED = ["timestamp", "time_close", *COLUMNS[1:]]
CHART, SYMBOL = 48, 56  # one bar, and one bar with its close time
ROADS = {
    "native_chart": CHART,
    "native_chart_pipe": CHART,
    "native_symbol": SYMBOL,
    "run_json_chart": CHART,
    "run_json_quoted_chart": CHART,
    "run_json_chart_pipe": CHART,
    "run_json_library_chart": CHART,
    "run_json_request_bars": CHART,
    "run_json_symbol": SYMBOL,
    "run_strategy_chart": CHART,
    "run_strategy_chart_without_numpy": CHART,
    "run_strategy_library_chart": CHART,
    "run_strategy_request_bars": CHART,
    "run_strategy_pinned_symbol": SYMBOL,
}


def write(path, rows, columns=COLUMNS, quote=""):
    """One-minute bars, about 60 bytes a row."""
    with path.open("w", encoding="ascii") as file:
        file.write(",".join(columns) + "\n")
        for i in range(rows):
            stamp, price = START + i * MINUTE, 27000 + i % 997
            close = f"{stamp + MINUTE}," if columns is PINNED else ""
            file.write(f"{stamp},{close}{quote}{price}.25{quote},{price + 1}.5,{price - 1}.75,"
                       f"{price}.5,{10 + i % 89}.642812\n")


def pinned(work, rows):
    """A probe folder whose manifest names the file by its hash."""
    sys.path.insert(0, str(ROOT / "scripts"))
    import test_run_strategy_requests as requests

    feed, digest = work / "feed.csv", hashlib.sha256()
    write(feed, rows, PINNED)
    with feed.open("rb") as file:
        while piece := file.read(1 << 20):
            digest.update(piece)
    name = digest.hexdigest()
    entry = dict(requests._manifest()["feeds"][0], timeframe="1", sha256=name,
                 bytes=feed.stat().st_size, columns=PINNED)
    probe = requests._materialize(work, requests._manifest(feeds=[entry]),
                                  files=(requests.TAPE_CSV, requests.LIBRARY))
    feed.rename(probe / "files" / name)
    return probe


@contextlib.contextmanager
def piped(path):
    """The file behind a named pipe, which must be read to its end."""
    pipe = path.with_suffix(".pipe")
    os.mkfifo(pipe)
    writer = subprocess.Popen(["sh", "-c", 'exec cat "$1" > "$2"', "sh", path, pipe])
    try:
        yield pipe
        assert writer.wait() == 0, f"{pipe}: the reader left before the end"
    finally:
        writer.kill()
        writer.wait()
        pipe.unlink()


def peak(pid):
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith("VmHWM:"):
            return int(line.split()[1]) * 1024
    raise AssertionError("NOT COMPARED: the system names no peak")


def native_peak(road, path, runner, work, look=peak):
    """The runner reads the bars in its load-only mode, then waits for this pipe."""
    chart, options = path, []
    if road == "native_symbol":
        chart, index = work / "chart.csv", work / "index.json"
        write(chart, 100)
        index.write_text(json.dumps({"symbols": {"TEST:OTHER": {"feeds": {"1": str(path)}}}}))
        options = ["--symbol-feeds", index]
    reader, writer = os.pipe()
    fcntl.fcntl(writer, fcntl.F_SETPIPE_SZ, 4096)
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("PINEFORGE_", "PF_"))}
    env.update(PF_BATCH_TEST_LOAD="1", PF_BATCH_DIAGNOSTIC_FD=str(writer))
    with on_one_processor():
        child = subprocess.Popen([runner, "--so", "unused", "--ohlcv", chart, *options,
                                  "--spill-dir", work], env=env, pass_fds=[writer])
    os.close(writer)
    try:
        said = os.read(reader, 10)
        assert said in (b"chart bar ", b"feed bar 0"), f"NOT COMPARED: the runner said {said!r}"
        return look(child.pid)
    finally:
        child.kill()
        child.wait()
        os.close(reader)


def python_reader(road, path, library):
    """The reader of one road, loaded but not yet called."""
    if road.startswith("run_json"):
        sys.path.insert(0, str(ROOT / "docker"))
        import run_json
        if road == "run_json_symbol":
            return lambda: run_json._load_symbol_feed(path, "TEST:OTHER", "1")
        if road == "run_json_request_bars":
            library = SimpleNamespace(strategy_set_aux_security_feed=None)
            return lambda: run_json._AuxSecurityFeed(library, path, "1")
        return lambda: run_json.load_bars(path, library)
    if road == "run_strategy_chart_without_numpy":
        sys.modules["numpy"] = None
    elif road not in ("run_strategy_library_chart", "run_strategy_pinned_symbol"):
        import numpy  # its own memory is no part of the reader
    sys.path.insert(0, str(ROOT / "scripts"))
    import run_strategy
    if road == "run_strategy_pinned_symbol":
        root = {run_strategy.REQUESTS_ROOT_ENV: str(path.parent)}
        return lambda: run_strategy.load_probe_requests(path, root)
    if road == "run_strategy_request_bars":
        return lambda: run_strategy._load_aux_bars_snapshot(path)
    loaded = ctypes.CDLL(str(library)) if library else None
    return lambda: run_strategy._load_bars(path, library=loaded)


def read(road, path, library=None):
    reader = python_reader(road, path, library)
    Path("/proc/self/clear_refs").write_text("5")  # the peak starts again from here
    kept = reader()
    assert kept
    print(peak("self"))


def measure(road, rows, runner, library, work):
    work.mkdir()
    if road == "run_strategy_pinned_symbol":
        path = pinned(work, rows)
    else:
        path = work / "bars.csv"
        write(path, rows, quote='"' if road == "run_json_quoted_chart" else "")
    with (piped(path) if road.endswith("_pipe") else contextlib.nullcontext(path)) as source:
        if road.startswith("native"):
            return native_peak(road, source, runner, work)
        with on_one_processor():
            said = subprocess.run([sys.executable, "-B", __file__, "--read", road, source, *library],
                                  stdout=subprocess.PIPE, check=True).stdout
        return int(said.split()[-1])


def main(road, runner=None, *library):
    row = ROADS[road]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        # Beside programs that need much memory the system takes pages of a library back, and one of
        # the two peaks lies lower for it. A reader that holds too much, or too little, does so in every pair.
        for pair in range(3):
            few = measure(road, 100, runner, library, Path(directory) / f"few-{pair}")
            many = measure(road, ROWS, runner, library, Path(directory) / f"many-{pair}")
            held = (many - few) / ROWS
            print(f"{road}: {held:.2f} bytes a row at the peak; the row that stays has {row}", flush=True)
            if row - 1 < held <= row + 1:
                break
    assert held > row - 1, "NOT COMPARED: the reader did not keep the rows"
    assert held <= row + 1, f"{road}: reading holds {held:.2f} bytes a row, not {row}"


if __name__ == "__main__":
    if sys.argv[1] == "--read":
        read(sys.argv[2], *map(Path, sys.argv[3:]))
    else:
        main(*sys.argv[1:])
