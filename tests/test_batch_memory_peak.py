# SPDX-License-Identifier: Apache-2.0
"""A memory limit never makes a run larger, in pineforge-run and in docker/run_json.py.

The chart and five other symbols come as binary files, and each symbol lacks some bars of
its own. Every run must write the same report. The case "time" is not in the test list:
start it by hand on a quiet machine, because three per cent is less than the noise of a
busy one.
"""
import json
from pathlib import Path
import statistics
import sys
import tempfile

from kept_pages import compares_memory, on_one_processor
from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_memory_limit import FIXED_CLOCK, RUN_JSON, launch

sys.path.insert(0, str(RUN_JSON.parent))
from pf_bars import convert_csv

BARS = 50_000
GIB = 1 << 30
LIMITS = (GIB // 16, GIB // 4, GIB, 8 * GIB)
# The peak of a child counts the process that starts it, so a small one starts it.
STARTER = """import os, sys
child = os.posix_spawn(sys.argv[2], sys.argv[2:], os.environ)
_, status, usage = os.wait4(child, 0)
with open(sys.argv[1], "w") as out:
    print(usage.ru_maxrss * 1024, usage.ru_utime + usage.ru_stime, file=out)
sys.exit(status != 0)
"""
# The system keeps no peak of the memory that belongs to no file. So this one looks every two
# milliseconds. What it reads is counted page by page.
WATCHER = """import os, sys, time
child = os.posix_spawn(sys.argv[2], sys.argv[2:], os.environ)
own = files = ended = 0
while not ended:
    try:
        with open(f"/proc/{child}/smaps_rollup") as told:
            size = dict(line.split()[:2] for line in told)
        own = max(own, int(size["Anonymous:"]))
        files = max(files, int(size["Rss:"]) - int(size["Anonymous:"]))
    except OSError:
        pass  # The program ends.
    time.sleep(0.002)
    ended, status, _ = os.wait4(child, os.WNOHANG)
with open(sys.argv[1], "w") as out:
    print(own * 1024, files * 1024, file=out)
sys.exit(status != 0)
"""


def write_bars(work, name, gap=0):
    """All bars for the chart; for a symbol all but the first of each gap."""
    source, binary = work / f"{name}.csv", work / f"{name}.bin"
    source.write_text(HEADER + "".join(bar(START + i * 5 * MINUTE, 100 + (7 * i + gap) % 97)
                                       for i in range(BARS) if not gap or i % gap), encoding="utf-8")
    convert_csv(source, binary, symbol=name, tf="5", feed=gap > 0)
    return binary


def started(starter, command, work, limit):
    """The report of one run, and the numbers that its starter wrote."""
    usage = work / "usage"
    with on_one_processor():
        report = json.loads(launch([sys.executable, "-I", "-S", "-c", starter, usage, *command],
                                   0, limit, FIXED_CLOCK))
    del report["elapsed_seconds"]  # The only field that two runs do not share.
    return report, usage.read_text().split()


def measured(command, work, limit):
    """The report, the peak in bytes and the processor time of one run."""
    report, (peak, seconds) = started(STARTER, command, work, limit)
    return report, int(peak), float(seconds)


def compare_peaks(command, work, runs=2, room=256 * 1024):
    wanted, peaks = None, {limit: [] for limit in (None, *LIMITS)}
    for limit in (None, *LIMITS) * runs:
        report, (own, files) = started(WATCHER, command, work, limit)
        wanted = wanted or report
        assert report == wanted, f"another report with limit {limit}"
        assert int(own) > 0, f"NOT COMPARED: nobody saw the run's memory with limit {limit}"
        peaks[limit].append((int(own), int(files)))
    sizes = {trade["qty"] for trade in wanted["trades"]}
    assert len(wanted["trades"]) > BARS // 200 and len(sizes) > 2, (
        f"NOT COMPARED: {len(wanted['trades'])} trades of the sizes {sizes}")
    print("peaks in bytes, the run's own memory and pages of files:", peaks)
    # The middle one counts: a single small run without a limit makes no other one too large.
    middle = {limit: [statistics.median(kind) for kind in zip(*taken)] for limit, taken in peaks.items()}
    above, files = ({limit: peak[kind] - middle[None][kind] for limit, peak in middle.items()}
                    for kind in (0, 1))
    # A limit makes no run larger. It bounds what the run itself keeps, so that is compared. The pages
    # of files, such as the program's code, are printed beside it.
    # expectation corrected: 1,000,000 -> 256 KiB, because a list on disk that grows is no
    # longer in memory twice.
    # expectation corrected: all memory of the process -> its own, because a run with a limit first
    # counts what it will need. The code for that comes in by 64 KiB, and the system may drop it again.
    figures = f"bytes above the run without a limit {above}, allowed {room}, and pages of files {files}"
    print(figures)
    if compares_memory(figures):
        assert max(above.values()) <= room, figures


def compare_times(command, work):
    seconds = {None: [], GIB: []}
    for _ in range(15):
        for limit, taken in seconds.items():
            taken.append(measured(command, work, limit)[2])
    free, limited = (statistics.median(taken) for taken in seconds.values())
    print(f"processor time: {free:.3f} s without a limit, {limited:.3f} s with 1 GiB")
    assert limited <= 1.03 * free, (free, limited)


def run(case, runner, module, work):
    chart, symbols = write_bars(work, "chart"), {}
    for number, gap in enumerate((29, 31, 37, 41, 43)):
        symbols[f"TEST:S{number}"] = {"feeds": {"5": write_bars(work, f"s{number}", gap).name}}
    index = work / "symbols.json"
    index.write_text(json.dumps({"symbols": symbols}), encoding="utf-8")
    request = ["--so", module, "--ohlcv-bin", chart, "--input-tf", "5", "--script-tf", "5",
               "--symbol-feeds", index, "--spill-dir", work]
    hosts = {"runner": [runner], "harness": [sys.executable, "-B", RUN_JSON]}
    if case == "time":
        for host in hosts.values():
            compare_times(host + request, work)
    else:
        # expectation corrected: 256 KiB -> 512 KiB and one run more, because the peak moves from run to run
        # without any limit: by up to 340 KiB in the Python program and 155 KiB in the C++ program.
        compare_peaks(hosts[case] + request, work, runs=3, room=512 * 1024)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
