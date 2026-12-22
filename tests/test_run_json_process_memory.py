"""docker/run_json.py under one memory limit for the whole program, with a compiled strategy.

Every run is the program in a process of its own, which names its highest memory use on
the error output when it ends. The closed profile's scratch area comes on top, so the sum
can be too high but never too low.

PINEFORGE_PROCESS_MEMORY_SO is run_json_process_memory_strategy.cpp as a library. The cases
of one container also need docker and PINEFORGE_PROCESS_MEMORY_IMAGE, an image with Python 3
in which that library loads. These and the cases named grid are started by hand.
"""
from __future__ import annotations

import ctypes
import fcntl
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
RUNNER = ROOT / "docker" / "run_json.py"
MIB = 1024 * 1024
AREA_BYTES = 128 * MIB


def become_the_closed_runner():
    """Open the closed profile's scratch area as descriptor 5 and start the runner in place."""
    libc = ctypes.CDLL(None, use_errno=True)
    area = libc.memfd_create(b"process-memory-test", 2)  # MFD_ALLOW_SEALING
    if area < 0:
        raise OSError(ctypes.get_errno(), "memfd_create")
    os.ftruncate(area, AREA_BYTES)
    fcntl.fcntl(area, 1033, 7)  # F_ADD_SEALS: its size stays as it is
    if area != 5:
        os.dup2(area, 5)
        os.close(area)
    os.execv(sys.executable, [sys.executable, "-B", str(RUNNER), *sys.argv[1:]])


if __name__ == "__main__":
    become_the_closed_runner()


import pytest

from kept_pages import compares_memory

sys.path.insert(0, str(ROOT / "docker"))
import pf_bars

MODULE = Path(os.environ["PINEFORGE_PROCESS_MEMORY_SO"]).resolve()
FIRST_MS = 1_735_689_600_000  # 2025-01-01 00:00 UTC
LIMIT = "--process-memory-limit"

# Python imports this module by itself when it starts.
TELL_THE_PEAK = '''
import atexit, json, os, sys

def tell():
    with open("/proc/self/status") as source:
        used = {"own": next(int(line.split()[1]) * 1024 for line in source
                            if line.startswith("VmHWM:"))}
    if os.path.exists("/sys/fs/cgroup/memory.peak"):
        with open("/sys/fs/cgroup/memory.peak") as source:
            used["container"] = int(source.read())
    print(json.dumps(used), file=sys.stderr)

atexit.register(tell)
'''


class Files:
    """Made-up bars in one folder. Every file is written once and then shared."""

    def __init__(self, folder):
        self.folder = folder
        (folder / "sitecustomize.py").write_text(TELL_THE_PEAK)

    def bars(self, number, minutes, count, kind):
        """Bars of the chart, or of other symbol `number`, as CSV or in the binary form."""
        name = "chart" if number is None else f"S{number}"
        path = self.folder / f"{name}-{minutes}m-{count}.csv"
        if not path.exists():
            price = [100 + (step * 7 + (number or 0)) % 23 / 4 for step in range(count + 1)]
            path.write_text("timestamp,open,high,low,close,volume\n" + "".join(
                f"{FIRST_MS + step * minutes * 60_000},{first},{max(first, last) + 1},"
                f"{min(first, last) - 1},{last},10\n"
                for step, (first, last) in enumerate(zip(price, price[1:]))))
        if kind == "csv":
            return path
        binary = path.with_suffix(".bin")
        if not binary.exists():
            pf_bars.convert_csv(path, binary, symbol=name, tf=str(minutes), feed=number is not None)
        return binary

    def run(self, *, symbols=0, rows=100_000, minutes=60, kind="csv", **inputs):
        """The options of a run whose chart spans the one-minute rows of the other symbols."""
        settings = {"symbols": symbols, **inputs}
        options = ["--so", str(MODULE), "--ohlcv" if kind == "csv" else "--ohlcv-bin",
                   str(self.bars(None, minutes, rows // minutes, kind)),
                   "--input-tf", str(minutes), "--script-tf", str(minutes),
                   "--inputs", json.dumps({name: str(value) for name, value in settings.items()})]
        if symbols:
            index = self.folder / f"{symbols}x{rows}-{kind}.json"
            index.write_text(json.dumps({"symbols": {
                f"TEST:S{number}": {"feeds": {"1": self.bars(number, 1, rows, kind).name}}
                for number in range(symbols)}}))
            options += ["--symbol-feeds", str(index)]
        return options


@pytest.fixture(scope="module")
def files(tmp_path_factory):
    return Files(tmp_path_factory.mktemp("files"))


def number_in(text, name, missing=0):
    found = re.search(rf'"{name}":(\d+)', text)
    return int(found[1]) if found else missing


def start(files, options, *, closed=False, image=None, hard_size=None):
    """(exit status, the one document, highest memory use) of one start of the program."""
    settings = {"PYTHONPATH": str(files.folder)}
    program = RUNNER
    if closed:
        settings |= {"PF_SCRATCH_ARENA_FD": "5", "PF_SCRATCH_ARENA_BYTES": str(AREA_BYTES)}
        program, options = Path(__file__).resolve(), [*options, "--profile", "jailed"]
    if image is None:
        python, environment = [sys.executable], {
            name: value for name, value in os.environ.items()
            if not name.startswith(("PINEFORGE_", "PF_SCRATCH_"))}
        environment |= settings
    else:
        size = [] if hard_size is None else [f"--memory={hard_size}", f"--memory-swap={hard_size}"]
        python, environment = [
            "docker", "run", "--rm", "--network=none", *size,
            *(f"--volume={path}:{path}:ro" for path in (ROOT, MODULE.parent, files.folder)),
            *(f"--env={name}={value}" for name, value in settings.items()), image, "python3"], None
    result = subprocess.run([*python, "-B", str(program), *options], env=environment,
                            stdin=subprocess.DEVNULL, capture_output=True, text=True)
    said = result.stderr.splitlines()
    assert len(said) == 1, (result.returncode, result.stderr[-4000:])
    assert result.stdout.endswith("\n") and result.stdout.count("\n") == 1, result.stdout[-4000:]
    used = json.loads(said[0])
    area = number_in(result.stdout, "scratch_arena_high_water_bytes", AREA_BYTES if closed else 0)
    return (result.returncode, result.stdout,
            used["own"] + area if image is None else used["container"])


def plan_of(files, options, **where):
    status, text, _ = start(files, [*options, "--memory-plan"], **where)
    assert status == 0, text
    return json.loads(text)


def same_report(first, second):
    """Apart from the duration, and from the area's level, which follows the stores' size."""
    left, right = (re.sub(r'"(elapsed_seconds|scratch_arena_high_water_bytes)":[^,}]*', "", text)
                   for text in (first, second))
    return left == right


def show(name, limit, peak):
    print(f"{name}: peak {peak}, limit {limit}, left {limit - peak}", flush=True)


profiles = pytest.mark.parametrize("closed", [False, True], ids=["ordinary", "closed"])


@profiles
@pytest.mark.parametrize("kind", ["csv", "binary"])
@pytest.mark.parametrize("symbols,rows", [
    pytest.param(2, 100_000, id="2x100000"),
    *(pytest.param(symbols, rows, id=f"grid-{symbols}x{rows}") for symbols, rows in (
        (1, 100_000), (5, 100_000), (10, 100_000), (10, 200_000)))])
def test_the_minimum_is_enough_and_no_run_passes_its_limit(files, symbols, rows, kind, closed):
    options = files.run(symbols=symbols, rows=rows, kind=kind, trades=100)
    status, plain, _ = start(files, options, closed=closed)
    assert status == 0, plain
    assert number_in(plain, "total_trades") == 100
    # The quantities hold the requested closes, and each of them is 100 or more.
    assert json.loads(plain)["trades"][-1]["qty"] > 100 * symbols
    minimum = plan_of(files, options, closed=closed)["minimum_bytes"]
    answers = []
    for more in (0, 16 * MIB, 64 * MIB):
        limit = minimum + more
        answers.append((limit, *start(files, [*options, LIMIT, str(limit)], closed=closed)))
        show(f"{symbols}x{rows} {kind} {'closed' if closed else 'ordinary'}", limit, answers[-1][-1])
    for limit, status, text, peak in answers:
        assert status == 0, text
        assert same_report(text, plain), f"another report with a limit of {limit}"
        if compares_memory(f"peak {peak}, limit {limit}"):
            assert peak <= limit


def test_the_number_of_trades_moves_no_part_and_all_stay_below_one_limit(files):
    limit, parts = None, []
    for trades in (100, 10_000, 200_000):
        options = files.run(rows=200_010, minutes=1, kind="binary", trades=trades)
        plan = plan_of(files, options)
        limit = limit or plan["minimum_bytes"]
        # The program is measured at every start, and these sums hold it.
        parts.append({name: size for name, size in plan.items() if name not in (
            "program", "spare", "minimum_bytes", "total_bytes")})
        status, text, peak = start(files, [*options, LIMIT, str(limit)])
        show(f"{trades} trades", limit, peak)
        assert status == 0, text
        assert number_in(text, "total_trades") == trades
        if compares_memory(f"peak {peak}, limit {limit}"):
            assert peak <= limit
    assert parts[0] == parts[1] == parts[2]
    assert same_report(text, start(files, options)[1]), "another report with the limit"


def test_one_byte_below_the_minimum_is_refused_before_a_bar_is_read(files):
    options = files.run(symbols=2)
    planned = plan_of(files, options)["minimum_bytes"]
    # As many bytes and rows as before, but the last row is no bar: reading it is an error.
    chart = options.index("--ohlcv") + 1
    text = Path(options[chart]).read_text()
    last = text.rindex("\n", 0, -1) + 1
    options[chart] = str(files.folder / "broken.csv")
    Path(options[chart]).write_text(text[:last] + "x" + text[last + 1:])

    def refusal(limit):
        status, line, _ = start(files, [*options, LIMIT, str(limit)])
        assert status == 1, line
        return json.loads(line)

    # Every start measures the program anew, so 20 of them name their minimum.
    named = []
    for _ in range(20):
        line = refusal(1)
        assert line["code"] == "setting_rejected", line
        named.append(int(line["args"].pop("minimum_bytes")))
        assert line["args"] == {"input": "process_memory_limit", "reason": "value_below_minimum"}
    print(f"minimum of 20 starts: {sorted(set(named))}, of the plan: {planned}", flush=True)
    assert max(named) <= planned
    assert refusal(min(named) - 1)["code"] == "setting_rejected"
    assert refusal(planned)["code"] == "chart_bars_unreadable"


@profiles
def test_a_script_that_takes_all_memory_ends_with_one_failure(files, closed):
    options = files.run(list=MIB // 8)  # 1 MiB on each of 1,666 bars
    limit = plan_of(files, options, closed=closed)["minimum_bytes"] + 16 * MIB
    status, text, peak = start(files, [*options, LIMIT, str(limit)], closed=closed)
    show("lists without end", limit, peak)
    line = json.loads(text)
    assert (status, line["code"], line["args"]) == (1, "out_of_memory", {}), line
    assert f"limit of {limit} bytes" in line["error"]
    if compares_memory(f"peak {peak}, limit {limit}"):
        assert peak <= limit


@profiles
def test_a_container_of_exactly_the_limit_holds_the_run(files, closed):
    where = {"closed": closed, "image": os.environ["PINEFORGE_PROCESS_MEMORY_IMAGE"]}
    options = files.run(symbols=10, trades=100)
    status, plain, _ = start(files, options, **where)
    assert status == 0, plain
    limit = plan_of(files, options, **where)["minimum_bytes"]
    status, text, peak = start(files, [*options, LIMIT, str(limit)], hard_size=limit, **where)
    show("whole container", limit, peak)
    assert status == 0, text
    assert same_report(text, plain), "another report in the container of that size"
