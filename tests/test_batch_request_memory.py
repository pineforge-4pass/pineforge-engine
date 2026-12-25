# SPDX-License-Identifier: Apache-2.0
"""A script with ten requests keeps to the limit that has room for all that its plan counts, writes the
same report and is fast with its number.

The chart and ten other symbols have one-minute bars in binary files. In the case "even" every
symbol has every bar. In the case "uneven" one symbol lacks every seventh bar, one starts late
and one ends early.

A run is slow because it needs the processor for longer or because it waits for its files. The
system counts both for each run: the processor time, and the calls that read or write.
"""
from functools import partial
import json
from pathlib import Path
import sys
import tempfile

from kept_pages import beside_each_other, compares_memory
from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_memory_limit import FIXED_CLOCK, launch
from test_batch_process_memory import LIMIT, all_in_memory, feeds, plan

BARS = 200_000
SYMBOLS = 10
# The peak of a child begins with the size of the process that starts it, so a small one starts the
# run. Its own limit protects the machine from a run that keeps no limit.
STARTER = """
import os, resource, sys
resource.setrlimit(resource.RLIMIT_DATA, (4 << 30, 4 << 30))
child = os.posix_spawn(sys.argv[2], sys.argv[2:], os.environ)
_, status, usage = os.wait4(child, 0)
with open("/proc/self/io") as told:
    calls = sum(int(line.split()[1]) for line in told if line.startswith(("syscr", "syscw")))
with open(sys.argv[1], "w") as end:
    print(usage.ru_maxrss * 1024, usage.ru_utime + usage.ru_stime, calls, file=end)
sys.exit(status != 0)
"""


def binary(runner, work, name, price, rows):
    source, target = work / f"{name}.csv", work / f"{name}.bin"
    source.write_text(HEADER + "".join(bar(START + i * MINUTE, price + (i // 13 + i // 700 * 3) % 97)
                                       for i in rows), encoding="utf-8")
    kind = "--chart" if name == "chart" else "--feed"
    launch([runner, "csv2bin", kind, "--symbol", name, "--tf", "1", source, target], 0)
    return target


def rows_of(number, uneven):
    rows = range(BARS)
    if uneven and number == 3:
        return [i for i in rows if i % 7 != 6]
    if uneven and number == 5:
        return rows[BARS // 3:]
    if uneven and number == 7:
        return rows[:2 * BARS // 3]
    return rows


def counted(command, work, size):
    """The report of a run with this limit, the most memory that the system saw it use, its processor
    time, and how often it read or wrote."""
    end = work / f"end-{size}"
    report = launch([sys.executable, "-I", "-S", "-c", STARTER, end, *command,
                     *([LIMIT, str(size)] if size else [])], 0, extra=FIXED_CLOCK)
    peak, seconds, calls = end.read_text(encoding="utf-8").split()
    return report, int(peak), float(seconds), int(calls)


def run(case, runner, module, work):
    chart = binary(runner, work, "chart", 100, range(BARS))
    index = feeds(work, {"symbols": {
        f"MEM:S{number:02}": {"feeds": {"1": binary(
            runner, work, f"S{number:02}", 10 * number, rows_of(number, case == "uneven")).name}}
        for number in range(1, SYMBOLS + 1)}})
    command = [runner, "--so", module, "--ohlcv-bin", chart, "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work, *index]
    document = plan(command)
    # With their smallest sizes the stores work from the disk, whatever its speed.
    smallest, usual = all_in_memory(document), document["total_bytes"]
    sizes = (None, smallest, usual)

    reports, peaks, seconds, calls = ({size: [] for size in sizes} for _ in range(4))
    for together in ((None, usual), (smallest,)) * 3:  # the fastest of three runs counts
        runs = beside_each_other(*(partial(counted, command, work, size) for size in together))
        for size, figures in zip(together, runs):
            for kept, figure in zip((reports, peaks, seconds, calls), figures):
                kept[size].append(figure)
    for size in sizes:
        print(f"{case}, {f'limit {size} bytes' if size else 'no limit'}: processor time "
              f"{', '.join(f'{one:.2f}' for one in seconds[size])} s, calls that read or write {calls[size]}, "
              f"highest use {max(peaks[size])} bytes", flush=True)
    trades = json.loads(reports[None][0])["trades"]
    assert len(trades) == BARS // 1000 and {trade["side"] for trade in trades} == {"long", "short"}, \
        f"NOT COMPARED: {len(trades)} trades"
    assert len({report for size in sizes for report in reports[size]}) == 1, "another report"
    for size in sizes[1:]:
        if compares_memory(f"highest use {max(peaks[size])} bytes, limit {size} bytes"):
            assert max(peaks[size]) <= size, (max(peaks[size]), size)
    more = max(calls[usual]) - min(calls[None])
    assert more < BARS, f"with its number the run reads or writes {more} times more, for {BARS} bars"
    free, limited = min(seconds[None]), min(seconds[usual])
    assert limited <= 1.3 * free, f"with its number {limited} s of the processor, without a limit {free} s"


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
