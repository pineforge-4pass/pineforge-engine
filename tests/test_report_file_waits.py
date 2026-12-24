# SPDX-License-Identifier: Apache-2.0
"""A run waits for the disk only with a report file that somebody has named.

pineforge-run reads its own file back, and nobody else can. So none of its writes goes past the page cache,
and nothing waits until the file has reached the disk. A file that is named with --report-sink is written as
it always was: each window of 64 KiB once, the last one again with the closing line, and one wait at the end.

usage: test_report_file_waits.py <runner> <the library that counts the waits> <strategy library>
"""
import json
from pathlib import Path
import sys
import tempfile

from test_batch_memory_limit import FIXED_CLOCK, launch
from test_batch_process_memory import bars

WINDOW, BARS = 64 * 1024, 20_000


def counted(command, counter, path):
    """The report, the writes past the page cache, and the waits until a file has reached the disk."""
    path.write_bytes(bytes(16))
    report = launch(command, 0, extra={"LD_PRELOAD": str(counter), "DISK_WAITS": str(path), **FIXED_CLOCK})
    numbers = path.read_bytes()
    return (report, *(int.from_bytes(numbers[at:at + 8], sys.byteorder) for at in (0, 8)))


def run(runner, counter, module, work):
    chart, named, spill = bars(work / "chart.csv", BARS, 1), work / "named", work / "spill"
    spill.mkdir()
    command = [runner, "--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--inputs", json.dumps({"hold": "40"}), "--spill-dir", spill]
    _, writes, waits = counted([*command, "--report-sink", named], counter, work / "waits")
    rows = named.read_bytes()
    full, rest = divmod(len(rows), WINDOW)
    usual = full + bool(rest) + bool((rows.rindex(b"\n", 0, -1) + 1) % WINDOW)
    print(f"a named file of {len(rows)} bytes: {writes} writes past the page cache, {waits} waits", flush=True)
    assert full > 4, f"NOT COMPARED: the file has only {len(rows)} bytes"
    assert (writes, waits) == (usual, 1), f"a named file is written otherwise than with {usual} writes and one wait"

    report, writes, waits = counted(command, counter, work / "waits")
    points = len(json.loads(report)["equity_curve"])
    print(f"the program's own file: {points} points, {writes} writes past the page cache, {waits} waits", flush=True)
    assert points >= BARS, f"NOT COMPARED: only {points} points in the report"
    assert (writes, waits) == (0, 0), "the run waits for the disk, and nobody can miss the file"


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*map(Path, sys.argv[1:]), Path(directory))
    print("PASS test_report_file_waits")
