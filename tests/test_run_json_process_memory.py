"""docker/run_json.py under one memory limit for the whole program, with a compiled strategy.

Every run is the program in a process of its own, which names its highest memory use on
the error output when it ends. The closed profile's scratch area comes on top, so the sum
can be too high but never too low.

PINEFORGE_PROCESS_MEMORY_SO is run_json_process_memory_strategy.cpp as a library. The cases
of one container also need docker and PINEFORGE_PROCESS_MEMORY_IMAGE, an image with Python 3
in which that library loads. Those whose files lie in memory mount them themselves, for which
they take a privileged container and Linux 6.6 or later. These and the cases named grid are
started by hand.
"""
from __future__ import annotations

import contextlib
import ctypes
from dataclasses import dataclass
import fcntl
import json
import os
from pathlib import Path
import re
import resource
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
RUNNER = ROOT / "docker" / "run_json.py"
MIB = 1024 * 1024
# The number of a run is this much above the size from which on all that is counted has room in memory.
FREE = 64 * MIB


def become_the_closed_runner():
    """Start the runner in place as a host starts its closed profile: with a scratch area of the
    given size as descriptor 5, and when asked in a process that may not write a file."""
    size = int(os.environ.get("PF_SCRATCH_ARENA_BYTES", 0))
    if size:
        libc = ctypes.CDLL(None, use_errno=True)
        area = libc.memfd_create(b"process-memory-test", 2)  # MFD_ALLOW_SEALING
        if area < 0:
            raise OSError(ctypes.get_errno(), "memfd_create")
        os.ftruncate(area, size)
        fcntl.fcntl(area, 1033, 7)  # F_ADD_SEALS: its size stays as it is
        if area != 5:
            os.dup2(area, 5)
            os.close(area)
    if os.environ.pop("NO_FILES", None):
        resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))
    os.execv(sys.executable, [sys.executable, "-B", str(RUNNER), *sys.argv[1:]])


if __name__ == "__main__":
    become_the_closed_runner()


import pytest

from kept_pages import compares_memory, on_one_processor
from test_batch_process_memory import ASK_THE_PLAN, CHANNEL, beside_a_channel, size_to_order

sys.path.insert(0, str(ROOT / "docker"))
import pf_bars
import run_json

MODULE = Path(os.environ["PINEFORGE_PROCESS_MEMORY_SO"]).resolve()
FIRST_MS = 1_735_689_600_000  # 2025-01-01 00:00 UTC
PLAN = "--memory-plan"
LIMIT = "--process-memory-limit"
CONTAINER = "--container-memory-limit"
SUMS = ("total_bytes", "files_bytes", "container_bytes", "container_disk_bytes", "scratch_area_bytes")

# Python imports this module by itself when it starts. What a plan held is nearly what the
# program held at its start, the size that the plan counts as one constant.
TELL_THE_PEAK = '''
import atexit, json, os, sys

def tell():
    with open("/proc/self/status") as source:
        used = {"own": next(int(line.split()[1]) * 1024 for line in source
                            if line.startswith("VmHWM:"))}
    if os.path.exists("/sys/fs/cgroup/memory.peak"):
        with open("/sys/fs/cgroup/memory.peak") as source:
            used["container"] = int(source.read())
    program = sys.modules["__main__"]
    if hasattr(program, "_program_bytes"):
        held, files, _, highest = program._program_bytes()
        used["held"] = max(held, highest - files - program._STACK_BYTES)
        used["counted"] = program._PROGRAM_START_BYTES
    used["seconds"] = sum(os.times()[:2])  # of the processor
    print(json.dumps(used), file=sys.stderr)

atexit.register(tell)
'''

# A machine without a disk keeps the files of a container in memory, yet its folders don't say
# so. An overlay above a tmpfs is the same: the program refuses only a plain tmpfs. The closed
# profile writes no file, so its report goes straight to the host.
FILES_IN_MEMORY = '''
set -e
mkdir -p /memory/lower /memory/upper /memory/work "$FILES"
cp -r /given/. /memory/upper
mount -t overlay overlay \\
    -o lowerdir=/memory/lower,upperdir=/memory/upper,workdir=/memory/work "$FILES"
[ -z "$PF_SCRATCH_ARENA_BYTES" ] || exec "$@"
status=0
"$@" > "$FILES/report.json" || status=$?
cat "$FILES/report.json"
exit "$status"
'''


class Files:
    """Made-up bars in one folder. Every file is written once and then shared."""

    def __init__(self, folder):
        self.folder = folder
        (folder / "sitecustomize.py").write_text(TELL_THE_PEAK)
        self.symbol = folder / "symbol.json"  # a run without the bars' step says so on the screen
        self.symbol.write_text('{"mintick": 0.25}')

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
        if not count:
            binary.touch()  # the converter takes no file without bars
        elif not binary.exists():
            pf_bars.convert_csv(path, binary, symbol=name, tf=str(minutes), feed=number is not None)
        return binary

    def strategy(self, symbols=0, **inputs):
        """The strategy with its inputs. A plan of this alone is the small file."""
        inputs = {"symbols": symbols, **inputs}
        return ["--so", str(MODULE), "--inputs",
                json.dumps({name: str(value) for name, value in inputs.items()})]

    def run(self, others=(), *, chart=1_666, minutes=60, target=None, kind="csv", shared=False,
            aux=0, **inputs):
        """The options of a run on a chart and so many one-minute bars of each other symbol,
        all in one file when they are shared, and of an auxiliary feed for the chart's own
        requests. The kind "count" names the numbers of bars in place of all files."""
        options = [*self.strategy(len(others), **inputs),
                   "--input-tf", str(minutes), "--script-tf", target or str(minutes),
                   "--syminfo", str(self.symbol)]
        if kind == "count":
            options += ["--chart-bars", str(chart)]
        else:
            options += ["--ohlcv" if kind == "csv" else "--ohlcv-bin",
                        str(self.bars(None, minutes, chart, kind))]
        if aux and kind == "count":
            options += ["--aux-bars", str(aux)]
        elif aux:
            options += ["--aux-security-feed", str(self.bars(None, 1, aux, "csv")),
                        "--aux-security-input-tf", "1"]
        if others:
            feeds = [rows if kind == "count" else
                     self.bars(0 if shared else number, 1, rows, kind).name
                     for number, rows in enumerate(others)]
            name = "-".join([kind, *(["shared"] if shared else []), *map(str, others)])
            index = self.folder / f"{name}.json"
            index.write_text(json.dumps({"symbols": {
                f"TEST:S{number}": {"feeds": {"1": feed}} for number, feed in enumerate(feeds)}}))
            options += ["--symbol-feeds", str(index)]
        return options


@pytest.fixture(scope="module")
def files(tmp_path_factory):
    return Files(tmp_path_factory.mktemp("files"))


@dataclass
class Ended:
    """One start of the program, from outside."""
    status: int
    text: str  # its one document
    peak: int  # the highest memory use, the closed profile's area on top
    seconds: float
    used: dict  # as its own process told it
    record: dict | None  # the memory record of a run with a limit


def number_in(text, name, missing=0):
    found = re.search(rf'"{name}":(\d+)', text)
    return int(found[1]) if found else missing


def with_settings(settings):
    """This process's variables, with these in place of all that steer the program."""
    return {**{name: value for name, value in os.environ.items()
               if not name.startswith(("PINEFORGE_", "PF_SCRATCH_"))}, **settings}


def start(files, options, *, limit=None, area=None, no_files=False, image=None, hard_size=None,
          files_in_memory=False, read_only=False, padding=0, more=()):
    """One run or plan. An area is the size of the scratch area of the closed profile, 0 when
    nobody has made one yet; without one the profile is the ordinary one."""
    settings = {"PYTHONPATH": str(files.folder), **dict(more)}
    program, record = RUNNER, files.folder / "record.json"
    recorded = limit is not None and image is None and not no_files  # a container only reads the folder
    if limit is not None:
        options = [*options, LIMIT, str(limit)]
    if recorded:
        options += ["--memory-record", str(record)]
    if padding:
        settings["PADDING"] = "x" * padding
    if area is not None:
        program, options = Path(__file__).resolve(), [*options, "--profile", "jailed"]
    if area:
        settings |= {"PF_SCRATCH_ARENA_FD": "5", "PF_SCRATCH_ARENA_BYTES": str(area)}
    if no_files:
        settings["NO_FILES"] = "1"
    command = [sys.executable if image is None else "python3", "-B", str(program), *options]
    environment = with_settings(settings)
    if image is not None:
        size = [] if hard_size is None else [f"--memory={hard_size}", f"--memory-swap={hard_size}"]
        size += ["--read-only"] if read_only else []
        given = f"--volume={files.folder}:{files.folder}:ro"
        if files_in_memory:
            settings |= {"FILES": str(files.folder), "TMPDIR": str(files.folder)}
            given = f"--volume={files.folder}:/given:ro"
            size += ["--privileged", "--tmpfs=/memory"]
            command = ["sh", "-c", FILES_IN_MEMORY, "sh", *command]
        command = ["docker", "run", "--rm", "--network=none", *size, given,
                   *(f"--volume={path}:{path}:ro" for path in (ROOT, MODULE.parent)),
                   *(f"--env={name}={value}" for name, value in settings.items()), image, *command]
        environment = None
    began = time.monotonic()
    with on_one_processor():
        result = subprocess.run(command, env=environment, stdin=subprocess.DEVNULL,
                                capture_output=True, text=True)
    seconds = time.monotonic() - began
    said = result.stderr.splitlines()  # a run that fails may say why in front of the numbers
    assert said and (len(said) == 1 or result.returncode), (result.returncode, result.stderr[-4000:])
    assert result.stdout.endswith("\n") and result.stdout.count("\n") == 1, result.stdout[-4000:]
    used = json.loads(said[-1])
    line = json.loads(record.read_text()) if recorded else None
    if image is None:
        # With many processors Linux adds up the pages of a process late, so the later one of
        # two readings of its highest use can be the smaller one. The larger one counts.
        peak = max(used["own"], line and line["peak_bytes"] or 0) \
            + number_in(result.stdout, "scratch_arena_high_water_bytes", area or 0)
    else:
        peak = used["container"]
    return Ended(result.returncode, result.stdout, peak, seconds, used, line)


def plan_of(files, options, **where):
    ended = start(files, [*options, PLAN], **where)
    assert ended.status == 0, ended.text
    return json.loads(ended.text)


def same_report(first, second, *more):
    """Apart from the duration, from the area's level, which follows the stores' size, and from
    these fields."""
    names = "|".join(("elapsed_seconds", "scratch_arena_high_water_bytes", *more))
    left, right = (re.sub(rf'"({names})":[^,}}]*', "", text) for text in (first, second))
    return left == right


def show(name, number, limit, run):
    print(f"{name}: number {number}, limit {limit}, peak {run.peak}, "
          f"peak / number {run.peak / number:.3f}, {run.seconds:.2f} s", flush=True)


def limited(files, name, options, *above_minimum, closed=False):
    """The plan, and the run with auto. That run, and one for each size above the least that has
    room for all that is counted, keeps its limit and gives the report of the run without one, and
    its record names the plan's number. So does a run with the smallest limit, but for its highest
    use: its heap goes to a file, whose pages count beside the limit. The closed profile has no such
    file, and it gets the scratch area that its plan asks for. All rows are printed before one of
    them is judged."""
    plan = plan_of(files, options, area=0 if closed else None)
    number, area, runs = plan["total_bytes"], plan.get("scratch_area_bytes"), []
    plain = start(files, options, area=area)
    assert plain.status == 0, plain.text[-4000:]
    name = f"{name}, {'closed' if closed else 'ordinary'} profile"
    print(f"{name}: without a limit peak {plain.peak}, {plain.seconds:.2f} s", flush=True)
    whole = number - FREE
    for limit in ("auto", *(whole + more for more in above_minimum), *([] if closed else [plan["minimum_bytes"]])):
        run = start(files, options, limit=limit, area=area)
        runs.append((number if limit == "auto" else limit, run))
        show(name, number, *runs[-1])
    for limit, run in runs:
        assert run.status == 0, run.text[-4000:]
        assert same_report(run.text, plain.text), f"another report with a limit of {limit}"
        assert (run.record["number_bytes"], run.record["limit_bytes"]) == (number, limit)
        assert run.record["peak_bytes"]
        if limit >= whole and compares_memory(f"peak {run.peak}, limit {limit}"):
            assert run.peak <= limit
        assert run.record["trades"] == number_in(run.text, "total_trades")
        assert run.record["code"] is None
    return plan, runs[0][1]


def size_of_work_files(process, folder, left_out=()):
    """The files of the work folder that the program has open, removed ones too, and those that
    stand there by name, each of them once. Names that begin like these are left out."""
    sizes = {}
    for place in (f"/proc/{process}/fd", folder):
        with contextlib.suppress(OSError):  # the program has ended
            for name in os.listdir(place):
                path = os.path.join(place, name)
                with contextlib.suppress(OSError):  # closed or removed in the meantime
                    known = path if place == folder else os.readlink(path)
                    if known.startswith(f"{folder}/") and not known[len(folder) + 1:].startswith(left_out):
                        info = os.stat(path)
                        sizes[info.st_dev, info.st_ino] = info.st_blocks * 512
    return sum(sizes.values())


OWN_FILES = ("#", "tmp")  # what Linux and Python call a temporary file that never had a name

# The program, which waits for a line of its input when its report is whole in its own file.
WAITING = '''
import sys
sys.path.insert(0, {folder!r})
import run_json

prepare = run_json._prepare_stream_report

def and_wait(*given, **more):
    report = prepare(*given, **more)
    print("whole", file=sys.stderr, flush=True)
    sys.stdin.readline()
    return report

run_json._prepare_stream_report = and_wait
sys.exit(run_json._host_main())
'''


def sizes_at_the_end(files, options):
    """The size of a run's work files when they take the most, of all and of those that the library
    writes. The program waits there until both are read. A look at them again and again could miss that
    moment on a machine with much other work, and it can meet a file of 8 MiB that is none of them: the
    library has it for a moment to find out whether the folder lies on a disk."""
    folder, program = files.folder / "work", files.folder / "waiting.py"
    folder.mkdir(exist_ok=True)
    program.write_text(WAITING.format(folder=str(RUNNER.parent)))
    settings = {"PYTHONPATH": str(files.folder), "TMPDIR": str(folder)}
    with subprocess.Popen([sys.executable, "-B", str(program), *options], env=with_settings(settings),
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as run:
        said = run.stderr.readline()
        sizes = [size_of_work_files(run.pid, str(folder), left_out) for left_out in ((), OWN_FILES)]
        report, _ = run.communicate(b"\n")
    assert said == b"whole\n" and run.returncode == 0, (said, report[-4000:])
    return sizes


def watched(files, options):
    """A run whose report goes into a file: its status, the highest size of its work files at one
    time, the highest of these and the report's file together, and the report."""
    folder, report, highest, together = files.folder / "work", files.folder / "report.json", 0, 0
    folder.mkdir(exist_ok=True)
    settings = {"PYTHONPATH": str(files.folder), "TMPDIR": str(folder)}
    with report.open("wb") as out, subprocess.Popen(
            [sys.executable, "-B", str(RUNNER), *options], env=with_settings(settings),
            stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.DEVNULL) as run:
        while run.poll() is None:
            size = size_of_work_files(run.pid, str(folder))
            highest = max(highest, size)
            together = max(together, size + os.fstat(out.fileno()).st_blocks * 512)
    return run.returncode, highest, together, report.read_bytes()


def left_in_files(files, options):
    """The highest size of a run's work files at one time, and the size of its report."""
    status, highest, _, report = watched(files, options)
    assert status == 0, report[-4000:]
    return highest, len(report)


def aux_count(aux, chart):
    """The engine copies the chart beside an auxiliary feed, so that counts at least as much."""
    return max(aux, chart) if aux else 0


def work_room(small, chart, others=(), aux=0):
    """What the plan counts for a run's work files, from the small file alone. Every bar of the
    chart has room for one closed trade."""
    formula = small["formula"]
    return (formula["work_file_fixed_bytes"] + formula["live_work_bytes"]
            + (formula["chart_bar_work_bytes"] + formula["closed_trade_work_bytes"]) * chart
            + formula["feed_bar_room_bytes"] * sum(others)
            + formula["aux_bar_room_bytes"] * aux_count(aux, chart))


def report_room(small, chart):
    """The same for the report: the rows of the bars and of a closed trade for each of them."""
    formula = small["formula"]
    return (formula["chart_bar_report_bytes"] + formula["closed_trade_report_bytes"]) * chart


def without_spare_room(plan):
    """This library says nothing of its order calls, so its plan also has room for long names and
    for a thousand orders and lots. Its runs need none of that: a closed trade with a short name
    leaves 1,664 bytes in work files."""
    return {"formula": {**plan["formula"], "closed_trade_work_bytes": 1664, "live_work_bytes": 0,
                        "live_report_bytes": 0}}


def plain_sums(small, chart, others=(), aux=0, sizes=None):
    """The numbers for a chart, one feed of each other symbol and an auxiliary feed, from the
    small file alone. The bar files have these sizes; without them every bar is a binary one."""
    formula, aux_bars = small["formula"], aux_count(aux, chart)
    counted = ((formula["chart_bar_bytes"] + formula["closed_trade_bytes"]) * chart
               + formula["aux_bar_bytes"] * aux_bars)
    for bars in others:
        counted += formula["symbol_bytes"] + formula["feed_bytes"] + formula["feed_bar_bytes"] * bars
    if sizes is None:
        sizes = [formula["bar_file_bytes"] * (chart + sum(others) + aux_bars)]
    bar_files, room, least = sum(sizes), work_room(small, chart, others, aux), "scratch_area_least_bytes"
    if least in formula:  # the closed profile: its work files lie in the scratch area
        area = max(formula[least], -(-room // MIB) * MIB)
        written, counted = 0, counted + area
    else:
        written = (room - formula["work_file_fixed_bytes"] + report_room(small, chart)
                   + formula["live_report_bytes"])
    counted += counted // formula["spare_divisor"]
    disk = formula["container_fixed_bytes"] + counted
    memory = -(-(disk + bar_files + written) // MIB) * MIB
    answer = {"total_bytes": formula["fixed_bytes"] + counted, "files_bytes": bar_files + written,
              "container_bytes": memory}
    if least in formula:
        return {**answer, "container_disk_bytes": memory, "scratch_area_bytes": area}
    return {**answer, "container_disk_bytes": -(-disk // MIB) * MIB}


def sums(plan):
    return {name: plan[name] for name in SUMS if name in plan}


profiles = pytest.mark.parametrize("closed", [False, True], ids=["ordinary", "closed"])


@profiles
@pytest.mark.parametrize("kind", ["csv", "binary"])
@pytest.mark.parametrize("symbols,rows", [
    pytest.param(2, 100_000, id="2x100000"),
    *(pytest.param(symbols, rows, id=f"grid-{symbols}x{rows}") for symbols, rows in (
        (0, 100_000), (1, 100_000), (5, 100_000), (10, 100_000), (10, 200_000)))])
def test_the_number_and_the_minimum_are_enough_for_the_same_report(files, symbols, rows, kind, closed):
    options = files.run([rows] * symbols, chart=rows // 60, kind=kind, trades=100)
    _, run = limited(files, f"{symbols}x{rows} {kind}", options, 0, 64 * MIB, closed=closed)
    assert run.record["trades"] == 100
    assert (run.record["chart_bars"], run.record["feed_bars"]) == (rows // 60, [rows] * symbols)
    # The quantities hold the requested closes, and each of them is 100 or more.
    assert json.loads(run.text)["trades"][-1]["qty"] > 100 * symbols


@profiles
def test_the_number_of_trades_never_moves_the_number(files, closed):
    numbers, levels, chart = set(), [], 100_010
    for trades in (2, 10_000, 100_000):
        options = files.run(chart=chart, minutes=1, kind="binary", trades=trades)
        plan, run = limited(files, f"{trades} trades", options, closed=closed)
        assert run.record["trades"] == trades
        numbers.add(plan["total_bytes"])
        if closed:
            levels.append(number_in(run.text, "scratch_arena_high_water_bytes"))
            print(f"{trades} trades: the highest use of the scratch area was {levels[-1]} of "
                  f"{plan['scratch_area_bytes']} bytes, {levels[-1] / chart:.0f} for a bar, "
                  f"{(levels[-1] - levels[0]) / max(1, trades - 2):.0f} more for a closed trade",
                  flush=True)
    assert len(numbers) == 1


@pytest.mark.parametrize("count", [1_000, pytest.param(10_000, id="grid-10000")])
def test_many_orders_lots_and_exits_keep_the_limit(files, count):
    """All of them have names that the script makes while it runs. The smallest limit is enough:
    what does not fit lies in a work file."""
    options = [*files.run(chart=120, minutes=1, waiting=count, lots=count, exits=1),
               "--overrides", json.dumps({"pyramiding": str(count + 4)})]
    limited(files, f"{count} waiting orders, open lots and exits", options, 0, 16 * MIB)


def test_the_target_timeframe_never_moves_the_number(files):
    others, inputs = [100_000] * 2, {"daily": 1, "trades": 20}
    expected = plain_sums(plan_of(files, files.strategy(2, **inputs)), 100_000, others)
    for target in ("1", "5", "60", "1D"):
        options = files.run(others, chart=100_000, minutes=1, target=target, kind="binary", **inputs)
        plan, _ = limited(files, f"target {target}", options)
        assert sums(plan) == expected, target


@profiles
def test_the_small_file_the_counts_and_the_files_name_the_number_of_a_run(files, closed):
    """Three symbols with different ranges: the chart with a daily request, and two others."""
    chart, others, inputs = 100_000, [40_000, 7_000], {"daily": 1, "trades": 100}
    area = 0 if closed else None
    small = plan_of(files, files.strategy(2, **inputs), area=area)
    counts = plan_of(files, files.run(others, chart=chart, minutes=1, kind="count", **inputs), area=area)
    options = files.run(others, chart=chart, minutes=1, **inputs)
    plan, run = limited(files, "three symbols", options, closed=closed)
    sizes = [files.bars(number, 1, rows, "csv").stat().st_size
             for number, rows in ((None, chart), *enumerate(others))]
    assert sums(counts) == plain_sums(small, chart, others)
    assert sums(plan) == plain_sums(small, chart, others, sizes=sizes)
    assert (run.record["chart_bars"], run.record["feed_bars"]) == (chart, others)
    if closed:  # the caller asks again when the area is there
        assert plan_of(files, options, area=plan["scratch_area_bytes"]) == plan


def test_an_auxiliary_feed_has_its_room_in_memory_and_in_files(files):
    """One-minute bars for the daily request of an hourly chart, and fewer bars than the chart."""
    small = plan_of(files, files.strategy(daily=1, trades=100))
    for aux in (1_666 * 60, 1_000):
        options = files.run(aux=aux, daily=1, trades=100)
        plan, _ = limited(files, f"auxiliary feed of {aux} bars", options)
        sizes = [files.bars(None, minutes, rows, "csv").stat().st_size
                 for minutes, rows in ((60, 1_666), (1, aux))]
        assert sums(plan) == plain_sums(small, 1_666, aux=aux, sizes=sizes)
        (work, _), room = left_in_files(files, options), work_room(without_spare_room(small), 1_666, aux=aux)
        print(f"auxiliary feed of {aux} bars: work files {work}, room {room}", flush=True)
        assert work <= room


FEW = {(0, 0), (1, 1), (999, 5), (1_000, 10)}


@pytest.mark.parametrize("kind", ["csv", "binary"])
@pytest.mark.parametrize("bars,symbols", [
    pytest.param(bars, symbols, id=f"{'' if (bars, symbols) in FEW else 'grid-'}{symbols}x{bars}")
    for bars in (0, 1, 999, 1_000, 1_000_000) for symbols in (0, 1, 5, 10)])
def test_files_and_their_counts_have_one_plan_on_the_line_from_no_bar_up(files, bars, symbols, kind):
    others = [bars] * symbols
    small = plan_of(files, files.strategy(symbols))
    counts = plan_of(files, files.run(others, chart=bars, minutes=1, kind="count"))
    plan = plan_of(files, files.run(others, chart=bars, minutes=1, kind=kind, shared=True))
    # Only the size of the files themselves is another one for CSV.
    sizes = [files.bars(number, 1, bars, kind).stat().st_size for number in (None, *[0] * symbols)]
    assert sums(plan) == plain_sums(small, bars, others, sizes=sizes)
    assert sums(counts) == plain_sums(small, bars, others)
    assert kind == "csv" or plan == counts


@pytest.mark.parametrize("bars", [10_000, pytest.param(100_000, id="grid-100000")])
def test_the_files_of_a_run_stay_in_the_room_that_is_counted_for_them(files, bars):
    """With two trades a bar shows what it leaves, with more a closed trade what it adds. All
    rows are printed before one of them is judged. The finished report is one of the work files
    here, so their highest size has it in it."""
    chart, rows = bars + 10, []
    for trades, others in ((2, []), (bars // 10, []), (bars, []), (bars, [bars] * 10)):
        options = files.run(others, chart=chart, minutes=1, kind="binary", trades=trades)
        plan, (work, report) = plan_of(files, options), left_in_files(files, options)
        rows.append((plan, others, work, report))
        few_work, few_report = rows[0][2:]
        more = max(1, trades - 2)
        print(f"{chart} bars, {trades} closed trades, {len(others)} other symbols: work files {work}, "
              f"{work / chart:.0f} for a bar, {(work - few_work) / more:.0f} more for a closed trade; "
              f"report {report}, {report / chart:.0f} for a bar, "
              f"{(report - few_report) / more:.0f} more for a closed trade", flush=True)
    for plan, others, work, report in rows:
        formula, needed = plan["formula"], without_spare_room(plan)
        assert work <= work_room(needed, chart, others)
        bar_files = formula["bar_file_bytes"] * (chart + sum(others))
        assert bar_files + work + report <= \
            plain_sums(needed, chart, others)["files_bytes"] + formula["work_file_fixed_bytes"]


@pytest.mark.parametrize("asked,found", [("123456789", "123456789"), ("auto", "any number of")],
                         ids=["a number", "auto"])
def test_the_library_is_loaded_with_the_limit_of_its_work_files(files, asked, found):
    # Expectation corrected: the number of the plan -> none with auto, because
    # docs/pages/memory-management.md now says that this number ends no run.
    run = start(files, [*files.run(stop=1), "--work-file-limit", asked])
    assert f"its work files may hold {found} bytes" in json.loads(run.text)["error"]


def test_the_limit_of_the_work_files_counts_the_program_s_own_too(files, monkeypatch):
    """The library sums only the files that it writes. A limit with room for those, but not for all
    files of the run, ends the run while the program puts the report together."""
    options = files.run(chart=10_010, minutes=1, kind="binary", trades=10_000)
    # The runs below have a number for their files, and by that the engine gets another size for its stores.
    # So this one has a number too, one that no run here reaches.
    everything, library = sizes_at_the_end(files, [*options, LIMIT, "auto", "--work-file-limit", str(1 << 30)])
    between, enough = (library + everything) // 2, everything + 2 * MIB
    monkeypatch.setenv("TMPDIR", str(files.folder / "work"))  # the same disk as above
    plain, stopped, whole = (start(files, [*options, *limit], limit="auto") for limit in (
        [], ["--work-file-limit", str(between)], ["--work-file-limit", str(enough)]))
    line = json.loads(stopped.text)
    print(f"10,000 closed trades: the library's files {library}, all files {everything}; with a limit "
          f"of {between}: {line.get('code')} {line.get('args')}", flush=True)
    # The program sums the files again before more than 1 MiB could have been added to them. The limit lies
    # further than that below all files, so that a sum is taken above it, and as far above the library's
    # files, so that they alone don't end the run.
    assert everything - library > 2 * MIB
    assert (stopped.status, line.get("code")) == (1, "run_resource_quota_exceeded"), stopped.text[-4000:]
    assert stopped.record["code"] == line["code"]
    assert line["error"] == (f"the run's work files need more than their limit of {between} bytes; "
                             "raise --work-file-limit")
    assert [line["args"][name] for name in ("stage", "artifact", "limit")] == ["assembly", "json", between]
    assert between < line["args"]["used"] <= between + MIB
    assert (plain.status, whole.status) == (0, 0), whole.text[-4000:]
    assert same_report(whole.text, plain.text)


@pytest.fixture
def no_disk(files, monkeypatch):
    """The program as in a container without a disk, on a machine that has one: it takes every folder
    for memory."""
    program = files.folder / "no_disk.py"
    program.write_text(f"import sys\nsys.path.insert(0, {str(RUNNER.parent)!r})\nimport run_json\n"
                       "run_json._files_in_memory = lambda folder: True\nsys.exit(run_json._host_main())\n")
    monkeypatch.setattr(sys.modules[__name__], "RUNNER", program)


def test_files_on_a_disk_take_nothing_of_the_container_of_their_run(files):
    """A run in the smallest container, with its report in a file and beside a report channel. All of
    its files lie on a disk, so it gives the report of a run without a limit."""
    options, asked = files.run(chart=30_010, minutes=1, kind="binary", trades=30_000), [
        *CHANNEL, "--report-sink-fd", "99"]  # a plan opens nothing

    def smallest(*beside_it):
        plan = plan_of(files, [*options, *beside_it])
        size = plan["container_disk_bytes"] - plan["total_bytes"] + plan["minimum_bytes"]
        return [CONTAINER, str(-(-size // MIB) * MIB)]

    assert plan_of(files, [*options, *smallest()])["work_file_limit"] is None
    plain, (status, highest, _, report) = start(files, options), watched(files, [*options, *smallest()])
    assert status == 0 and same_report(report.decode(), plain.text), report[:4000]
    assert highest > 8 * MIB, f"NOT COMPARED: {highest} bytes in work files"
    report, rows, told, _ = beside_a_channel(
        [sys.executable, "-B", str(RUNNER), *options, *smallest(*asked)], files.folder, {})
    assert told["failure"] is None and rows, (told, report[:4000])
    assert number_in(report.decode(), "total_trades") == 30_000


def least_room(plan, bar_files):
    """The smallest container without a disk in which the program has room for all that is counted. The
    files of the run have only the room of the small files there."""
    own = plan["files_bytes"] - bar_files
    return -(-(plan["container_bytes"] - own - FREE) // MIB) * MIB


def test_one_limit_for_all_ends_a_run_before_its_files_fill_the_memory(files, no_disk):
    """One run in a container with little room for its files, and in one of the size that its plan
    names. Its report goes into a file, which counts with the others."""
    options = files.run(chart=30_010, minutes=1, kind="binary", trades=30_000)
    plan, rows = plan_of(files, options), []
    smallest = least_room(plan, 30_010 * 48)
    refused = json.loads(start(files, [*options, CONTAINER, "1"]).text)["args"]
    assert int(refused["minimum_bytes"]) == plan["container_refused_below_bytes"] <= smallest
    for size in (smallest, plan["container_bytes"]):
        limited_run = [*options, CONTAINER, str(size)]
        share = plan_of(files, limited_run)["work_file_limit"]
        rows.append((share, *watched(files, limited_run)))
        print(f"container of {size}: share for files {share}, status {rows[-1][1]}, work files "
              f"{rows[-1][2]}, with the report {rows[-1][3]}", flush=True)
    (share, status, _, together, text), (_, whole, needed, _, report) = rows
    line = json.loads(text)
    assert (status, line["code"], line["args"]["limit"]) == (1, "run_resource_quota_exceeded", share)
    # expectation corrected: the sentence ended with "a larger container" -> it names the size of one
    # that holds the run. docs/pages/memory-management.md: "When it is smaller than `container_bytes`,
    # the message names that size too".
    assert line["error"] == (
        f"the run's work files need more than their limit of {share} bytes; their share of a container "
        f"of {smallest // MIB} MiB ({smallest} bytes) is {share // MIB} MiB ({share} bytes): "
        f"give the run a larger container; one {size_to_order(plan)}")
    assert together <= share + MIB
    assert whole == 0 and needed > share + MIB, report[-4000:]  # so the first one had to end


def test_the_copy_of_a_report_channel_has_its_part_in_the_same_limit(files, no_disk):
    """The same run beside a report channel. The program that watches it has its files in the same
    memory: a copy of the report, which it hands on when it is whole."""
    options, asked = files.run(chart=30_010, minutes=1, kind="binary", trades=30_000), [
        *CHANNEL, "--report-sink-fd", "99"]  # a plan opens nothing
    command, ended = [sys.executable, "-B", str(RUNNER), *options, CONTAINER], []
    refused = json.loads(beside_a_channel([*command, "1"], files.folder, {})[0])
    usual = plan_of(files, [*options, *asked])
    smallest = least_room(usual, 30_010 * 48)
    assert int(refused["args"]["minimum_bytes"]) == usual["container_refused_below_bytes"] <= smallest
    for size in (smallest, usual["container_bytes"]):
        plan = plan_of(files, [*options, *asked, CONTAINER, str(size)])
        shares = plan["work_file_limit"] + plan["report_channel_limit"]
        ended.append((shares, *beside_a_channel([*command, str(size)], files.folder, {})))
        print(f"container of {size}: shares for files {shares}, in files {ended[-1][-1]}", flush=True)
    (shares, text, rows, told, most), (_, report, whole, delivered, needed) = ended
    line = json.loads(text)
    # Either program can be the first to need more than its share. No row goes out then.
    assert (line["code"], rows) == ("run_resource_quota_exceeded", b"") and told["failure"], line
    assert f"container of {smallest // MIB} MiB ({smallest} bytes)" in line["error"], line
    # expectation corrected: both ended with "a larger container" -> the run names the size of one that
    # holds it, as in the test above, and the other program says who names it.
    # docs/pages/memory-management.md: "it asks for the plan".
    asks = ": give the run a larger container; "
    assert line["error"].endswith((f"{asks}one {size_to_order(usual)}", asks + ASK_THE_PLAN)), line
    assert most <= shares + MIB
    assert delivered["failure"] is None and whole, delivered
    assert number_in(report.decode(), "total_trades") == 30_000
    assert needed > shares + MIB  # so the first one had to end


def test_twenty_starts_print_one_plan(files):
    options = [*files.run([1_000] * 2, chart=1_000, minutes=1), PLAN]
    deep = files.folder / ("long" * 50)
    deep.symlink_to(files.folder)
    far = [option.replace(str(files.folder), str(deep.joinpath(*[deep.name] * 9)))
           for option in options]
    starts = [start(files, paths, padding=padding)
              for _ in range(5) for paths in (options, far) for padding in (0, 100_000)]
    print(f"20 plans held at most {max(one.used['held'] for one in starts)} of the "
          f"{starts[0].used['counted']} bytes counted for the program's start and took "
          f"{min(one.seconds for one in starts):.2f} to {max(one.seconds for one in starts):.2f} s",
          flush=True)
    assert starts[0].status == 0, starts[0].text
    assert len({one.text for one in starts}) == 1


@pytest.mark.parametrize("changed,closed", [
    (["--overrides", '{"pyramiding": 10000}'], False), (["--memory-limit", str(8 * MIB)], False),
    ([], True)],
    ids=["pyramiding", "stores", "closed profile"])
def test_the_small_file_does_not_fit_another_setting(files, changed, closed):
    # The fixed bytes are whole MiB, so a change of some KiB can leave them as they are.
    small = plan_of(files, files.strategy(2))
    options = files.run([1_000] * 2, chart=1_000, minutes=1, kind="count")
    plan = plan_of(files, [*options, *changed], area=0 if closed else None)
    assert plan["total_bytes"] != plain_sums(small, 1_000, [1_000] * 2)["total_bytes"]


@profiles
def test_grid_the_time_that_smaller_stores_cost(files, closed):
    options = files.run([100_000] * 10, chart=100_000, minutes=1, kind="binary", daily=1, trades=10_000)
    area = plan_of(files, options, area=0 if closed else None).get("scratch_area_bytes")

    def seconds(limit, *more):
        runs = [start(files, [*options, *more], limit=limit, area=area) for _ in range(3)]
        assert all(run.status == 0 for run in runs), runs[0].text[-4000:]
        return min(run.seconds for run in runs)

    name = f"10x100000, {'closed' if closed else 'ordinary'} profile"
    print(f"{name}: {seconds(None):.2f} s without a limit", flush=True)
    for size in (None, 8, 16, 32, 64):
        more = [] if size is None else ["--memory-limit", str(size * MIB)]
        plan = plan_of(files, [*options, *more], area=area)
        print(f"{name}: {seconds('auto', *more):.2f} s with auto and "
              f"{f'--memory-limit {size} MiB' if size else 'no --memory-limit'}, "
              f"number {plan['total_bytes']}, stores {plan['stores']}", flush=True)
        assert size is None or plan["stores"] == size * MIB


def test_one_byte_below_the_minimum_is_refused_before_a_bar_is_read(files):
    options = files.run([100_000] * 2)
    minimum = plan_of(files, options)["minimum_bytes"]
    # As many bytes and rows as before, but the last row is no bar: reading it is an error.
    chart = options.index("--ohlcv") + 1
    text = Path(options[chart]).read_text()
    last = text.rindex("\n", 0, -1) + 1
    options[chart] = str(files.folder / "broken.csv")
    Path(options[chart]).write_text(text[:last] + "x" + text[last + 1:])
    refused = json.loads(start(files, options, limit=minimum - 1).text)
    assert (refused["code"], refused["args"]) == ("setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(minimum)})
    assert json.loads(start(files, options, limit=minimum).text)["code"] == "chart_bars_unreadable"


@profiles
def test_a_script_that_takes_all_memory_ends_with_one_failure(files, closed):
    options = files.run(list=MIB // 8)  # 1 MiB on each of 1,666 bars
    plan = plan_of(files, options, area=0 if closed else None)
    number = plan["total_bytes"]
    # With files for its memory the run would go on.
    run = start(files, options, limit="auto", area=plan.get("scratch_area_bytes"),
                more={"PINEFORGE_HEAP_FILES": "off"})
    show("lists without end", number, number, run)
    line = json.loads(run.text)
    assert (run.status, line["code"], line["args"]) == (1, "out_of_memory", {}), line
    assert f"limit of {number} bytes" in line["error"]
    assert (run.record["code"], run.record["limit_bytes"]) == ("out_of_memory", number)
    if compares_memory(f"peak {run.peak}, limit {number}"):
        assert run.peak <= number


def test_a_script_whose_list_needs_more_than_the_limit_goes_on(files):
    options = files.run(list=MIB // 64)  # 128 KiB on each of 1,666 bars, all in one list
    plain, run = start(files, options), start(files, options, limit="auto")
    assert (plain.status, run.status) == (0, 0), (plain.text[-2000:], run.text[-2000:])
    assert same_report(run.text, plain.text), "another report with a limit"
    print(f"{run.seconds:.2f} s, {plain.seconds:.2f} s without a limit, {run.record}", flush=True)
    assert run.record["code"] is None and run.record["moves"] > 1, run.record
    assert run.record["moved_bytes"] > 100 * MIB, run.record


@pytest.mark.parametrize("limit", [[], [LIMIT, str(1 << 30)], ["--memory-limit", str(64 * MIB)]],
                         ids=["no limit", "a larger limit", "a limit for the stores"])
def test_a_script_whose_list_needs_more_than_the_system_gives_goes_on(files, monkeypatch, limit):
    """The system shows a container of 128 MiB to the program, which then stays inside by itself."""
    options, record = [*files.run(list=MIB // 64), *limit], files.folder / "found.json"
    group, program = files.folder / "group", files.folder / "contained.py"
    group.mkdir(exist_ok=True)
    (group / "memory.max").write_text(f"{128 * MIB}\n")
    program.write_text(f"import sys\nsys.path.insert(0, {str(RUNNER.parent)!r})\nimport run_json\n"
                       f"run_json._CONTAINER_GROUP, _host_main = {str(group)!r}, run_json._host_main\n"
                       "sys.exit(_host_main())\n")
    plain = start(files, options)
    monkeypatch.setattr(sys.modules[__name__], "RUNNER", program)
    run = start(files, [*options, "--memory-record", str(record)])
    assert (plain.status, run.status) == (0, 0), (plain.text[-2000:], run.text[-2000:])
    line = json.loads(record.read_text())
    print(f"{run.seconds:.2f} s, {plain.seconds:.2f} s without a container, {line}", flush=True)
    assert same_report(run.text, plain.text), "another report in a container"
    assert line["moved_bytes"] > 100 * MIB and line["limit_bytes"] < 1 << 30, line


@pytest.mark.parametrize("code,limit,stop,chart", [
    ("setting_rejected", 1, 0, None),
    ("strategy_runtime_error", "auto", 50, None),
    ("chart_bars_unreadable", "auto", 0, "missing.csv")])
def test_the_record_has_the_code_of_a_failed_run(files, code, limit, stop, chart):
    options = files.run(stop=stop)
    if chart is not None:
        options[options.index("--ohlcv") + 1] = str(files.folder / chart)
    run = start(files, options, limit=limit)
    assert run.status == 1, run.text[-4000:]
    assert run.record["code"] == json.loads(run.text)["code"] == code
    assert run.record["trades"] is None


# --- the closed profile's own rows ---------------------------------------------------

def test_a_host_that_forbids_every_file_gets_the_ordinary_report(files):
    """The plan first, then the run with the area that it asks for. Neither may write a file, and
    the report goes into a pipe."""
    options = files.run([1_000] * 2, trades=1_000)
    plan = plan_of(files, options, area=0, no_files=True)
    run = start(files, options, limit="auto", area=plan["scratch_area_bytes"], no_files=True)
    plain = start(files, options)
    assert (run.status, plain.status) == (0, 0), run.text[-4000:]
    assert same_report(run.text, plain.text, "run_profile", "scratch_arena_jailed",
                       "scratch_arena_bytes"), "another report than the ordinary profile's"


def test_an_area_that_is_too_small_is_named_with_the_size_it_should_have(files):
    # The closed trades alone are rows of 2 MB, and with its smallest stores a run keeps few of them.
    options = files.run(chart=10_010, minutes=1, trades=10_000)
    plan = plan_of(files, options, area=MIB)
    run = start(files, options, limit=plan["total_bytes"] - FREE, area=MIB)
    line = json.loads(run.text)
    assert (run.status, line["code"]) == (1, "report_sink_failed"), line
    assert line["args"]["reason"] == "arena_exhausted"
    assert f"the scratch area has {MIB} bytes" in line["error"]
    assert f"{plan['scratch_area_bytes']} (scratch_area_bytes)" in line["error"]


def test_the_plan_holds_the_engine_s_own_count_of_the_order_tables(files):
    """The closed profile's tables grow with the bars. The plan asks for them once, and each bar
    adds its place in them."""
    ordinary, closed = (plan_of(files, files.strategy(), area=area) for area in (None, 0))
    each = closed["formula"]["chart_bar_bytes"] - ordinary["formula"]["chart_bar_bytes"]
    library = run_json.load_strategy(MODULE)
    state = run_json.create_strategy(library, run_json.uses_checked_settings(library))

    def counted():
        question = run_json.MemoryPlanInputC(ctypes.sizeof(run_json.MemoryPlanInputC), 1)
        return run_json._engine_memory_plan(library, state, question).fixed_bytes

    without = counted()
    for bars in (0, 1, 1_000, 100_010):
        run_json.apply_scratch_tables(library, state, run_json.default_scratch_manifest(bars))
        assert counted() - without <= closed["engine"] - ordinary["engine"] + each * bars, bars
    library.strategy_free(state)


# --- a container around the program ----------------------------------------------------

@profiles
def test_a_container_of_exactly_the_limit_holds_the_run(files, closed):
    where = {"image": os.environ["PINEFORGE_PROCESS_MEMORY_IMAGE"]}
    options = files.run([100_000] * 10, trades=100)
    plan = plan_of(files, options, area=0 if closed else None, **where)
    limit, where["area"] = plan["total_bytes"] - FREE, plan.get("scratch_area_bytes")
    plain = start(files, options, **where)
    assert plain.status == 0, plain.text[-4000:]
    run = start(files, options, limit=limit, hard_size=limit, **where)
    show("whole container", limit, limit, run)
    assert run.status == 0, run.text[-4000:]
    assert same_report(run.text, plain.text), "another report in the container of that size"


@pytest.mark.parametrize("closed,in_memory", [(False, True), (False, False), (True, True)],
                         ids=["files in memory", "files on a disk", "closed profile"])
@pytest.mark.parametrize("symbols", [1, 2, 5, 10])
def test_a_container_of_its_own_number_holds_the_run(tmp_path, symbols, closed, in_memory):
    """All other files stay out of the folder: in memory, they would count against the run. A
    trade closes on nearly every bar."""
    files, where = Files(tmp_path), {"image": os.environ["PINEFORGE_PROCESS_MEMORY_IMAGE"]}
    options = files.run([100_000] * symbols, chart=100_000, minutes=1, trades=99_990)
    plan = plan_of(files, options, area=0 if closed else None, **where)
    where["area"] = plan.get("scratch_area_bytes")
    plain = start(files, options, **where)
    assert plain.status == 0, plain.text[-4000:]
    size, limit = plan["container_bytes" if in_memory else "container_disk_bytes"], "auto"
    if in_memory and not closed:
        # expectation corrected: the limit for the program alone -> the one for the container, because
        # docs/pages/memory-management.md now says that files in memory come on top of the first.
        options, limit = [*options, CONTAINER, "auto"], None
    run = start(files, options, limit=limit, hard_size=size, files_in_memory=in_memory, **where)
    show(f"container of {size}, {symbols} symbols, files {'in memory' if in_memory else 'on a disk'}"
         f"{', closed profile' if closed else ''}", size, plan["total_bytes"], run)
    assert run.status == 0, run.text[-4000:]
    assert same_report(run.text, plain.text), "another report in the container of that size"
    if compares_memory(f"own peak {run.used['own']}, limit {plan['total_bytes']}"):
        assert run.used["own"] <= plan["total_bytes"]


@pytest.mark.parametrize("symbols", [1, 10])
def test_a_container_that_writes_to_no_disk_holds_a_run_with_its_files_in_memory(tmp_path, symbols):
    """Its file system can only be read, so a run without the option finds no folder for its files."""
    files, where = Files(tmp_path), {"image": os.environ["PINEFORGE_PROCESS_MEMORY_IMAGE"]}
    options = files.run([100_000] * symbols, chart=100_000, minutes=1, trades=99_990)
    plain = start(files, options, **where)
    assert plain.status == 0, plain.text[-4000:]
    refused = start(files, options, read_only=True, **where)
    assert refused.status == 1 and "to a disk-backed directory" in refused.text, refused.text[-4000:]
    options += ["--work-files", "memory"]
    plan = plan_of(files, options, **where)
    size = plan["container_bytes"]
    assert plan["container_disk_bytes"] == size, plan
    run = start(files, [*options, CONTAINER, "auto"], hard_size=size, read_only=True, **where)
    show(f"container of {size}, {symbols} symbols, nothing on a disk", size, plan["total_bytes"], run)
    assert run.status == 0, run.text[-4000:]
    assert same_report(run.text, plain.text), "another report with its files in memory"
