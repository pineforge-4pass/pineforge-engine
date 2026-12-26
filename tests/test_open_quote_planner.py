# SPDX-License-Identifier: Apache-2.0
"""The count of rows ahead of a run with a report window (src/selected_capacity_csv_reader.cpp) refuses a price file
with an open quotation mark, with two columns of one name that differ, with a row of another length than the header, or
with times in another unit than milliseconds, where pineforge-run refuses it, for the same place, and has the same bars
of any other.

usage: test_open_quote_planner.py <pineforge-run-test> <planner_reads>
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from test_batch_csv_read import load
from test_open_quote import BROKEN, WHOLE, refusal
import test_row_cells as row_cells
from test_stamp_units import READ, REFUSED, file
from test_twin_columns import ALIKE, APART


def runner_says(runner, work, path):
    result, rows = load(runner, work, path)
    if result.returncode:
        return refusal(result.stdout)[0].removeprefix(f"--ohlcv: {path}")
    return [struct.unpack("<5dq", bar) for bar in rows["chart"]]


def planner_says(planner, path):
    result = subprocess.run([planner, path], capture_output=True, text=True)
    if result.returncode:
        return result.stderr.removesuffix("\n").removeprefix("CSV")
    return [tuple(map(float, line.split())) for line in result.stdout.splitlines()]


if __name__ == "__main__":
    runner, planner = (Path(name).resolve() for name in sys.argv[1:])
    refused = {f"open {name}": text for name, (text, *_) in BROKEN.items()}
    # It takes no file of TradingView's, and the chart's closing times are none of its columns.
    refused |= {f"apart: {name}": text for name, (text, *_, column) in APART.items()
                if text.startswith("timestamp") and column != "time_close"}
    # Nor does it take a blank line.
    refused |= {f"cells: {name}": text for name, (text, *_) in row_cells.REFUSED.items()
                if text.startswith("timestamp") and "\n\n" not in text}
    refused |= {name: text for name, (_, text, *_) in REFUSED.items() if "\n\n" not in text}
    files = refused | WHOLE | {
        f"alike: {name}": text for name, text in ALIKE.items() if text.startswith("timestamp")} | {
        f"cells: {name}": text for name, text in row_cells.READ.items()
        if text.startswith("timestamp") and "\n\n" not in text} | {
        name: file(times) for name, (_, times) in READ.items()}
    wrong = []
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        path = Path(directory) / "prices.csv"
        for name, text in files.items():
            path.write_bytes(text.encode())
            expected, got = runner_says(runner, path.parent, path), planner_says(planner, path)
            assert isinstance(expected, str) == (name in refused), f"NOT COMPARED: {name}: {expected}"
            if got != expected:
                wrong.append(f"{name}: the runner: {expected}; the planner: {got}")
    assert not wrong, "\n".join(["", *wrong])
    print("PASS test_open_quote_planner")
