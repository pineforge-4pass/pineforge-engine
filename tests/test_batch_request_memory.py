# SPDX-License-Identifier: Apache-2.0
"""A script with ten requests keeps to the limit that has room for all that its plan counts, writes the
same report and is fast with its number.

The chart and ten other symbols have one-minute bars in binary files. In the case "even" every
symbol has every bar. In the case "uneven" one symbol lacks every seventh bar, one starts late
and one ends early.
"""
import json
from pathlib import Path
import sys
import tempfile
import time

from kept_pages import compares_memory
from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_memory_limit import launch
from test_batch_process_memory import LIMIT, all_in_memory, feeds, measured, plan

BARS = 200_000
SYMBOLS = 10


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

    seconds, peaks, reports = ({size: kind() for size in sizes} for kind in (list, list, set))
    for _ in range(2):  # the faster of two runs counts
        for size, taken in seconds.items():
            begin = time.monotonic()
            output, code, peak = measured([*command, *([LIMIT, str(size)] if size else [])], work)
            taken.append(time.monotonic() - begin)
            assert code == 0, output[:2000]
            peaks[size].append(peak)
            reports[size].add(output)
    free, slowest, limited = (min(seconds[size]) for size in sizes)
    print(f"{case}: without a limit {free:.2f} s, highest use {max(peaks[None])} bytes; "
          f"with {smallest} bytes {slowest:.2f} s, {max(peaks[smallest])}; "
          f"with {usual} bytes {limited:.2f} s, {max(peaks[usual])}", flush=True)
    trades = json.loads(next(iter(reports[None])))["trades"]
    assert len(trades) == BARS // 1000 and {trade["side"] for trade in trades} == {"long", "short"}, \
        f"NOT COMPARED: {len(trades)} trades"
    assert len(reports[None]) == 1 and reports[smallest] == reports[usual] == reports[None], "another report"
    for size in sizes[1:]:
        if compares_memory(f"highest use {max(peaks[size])} bytes, limit {size} bytes"):
            assert max(peaks[size]) <= size, (max(peaks[size]), size)
    assert limited <= 1.3 * free, (limited, free)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
